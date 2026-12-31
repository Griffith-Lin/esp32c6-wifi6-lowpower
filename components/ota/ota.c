/*
 * OTA 升级组件（云端分片 OTA + CRC32 + AES-128）
 *
 * 流程（设备端）：
 *   1) 从云端拉取 OTA 清单（JSON，放在阿里云 OSS 上）：
 *        version / size / crc32 / url / aes_key / aes_iv / chunk_size
 *   2) 选中空闲 OTA 分区（A/B：factory 兜底，ota_0 / ota_1 交替写入）
 *   3) 按 chunk_size 用 HTTP Range 分片下载固件（每片单独请求，失败重试）
 *   4) 每片先 AES-128-CTR 解密，再累计 CRC32，再写入空闲分区
 *   5) 全部下完比对整包 CRC32；esp_ota_end() 校验镜像；esp_ota_set_boot_partition()
 *      切换启动分区；重启进入新固件
 *   6) 任何一步失败：esp_ota_abort() 清掉半截镜像、断开 WiFi、返回 —— 不重启、
 *      不影响低功耗主线（app.c 的休眠唤醒流程照常跑）
 *
 * 为什么用 AES-CTR 而不是 CBC：
 *   分片是「按偏移随机访问」的，CTR 的计数器块 = IV + 块号，任意分片都能独立解密
 *   （CBC 需要知道前一块密文，分片之间就有依赖）。服务端加密时按 16 字节对齐分块
 *   即可，设备端每片只需把计数器推到 offset/16 处。
 *
 * 为什么 CRC32 校验的是「解密后的明文」：
 *   服务端对原始 .bin 算 CRC32 写进清单，设备先解密再累计 CRC32，最后与清单比对；
 *   这样既验证了传输完整性，也验证了解密结果（key/iv 不对会直接校验失败）。
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "mbedtls/aes.h"
#include "cJSON.h"

#include "ota.h"
#include "net.h"

static const char *TAG = "ota";

/*
 * 云端 OTA 清单地址（阿里云 OSS 上的对象，设备直接 HTTP(S) GET）。
 *   生产：https://<bucket>.oss-cn-<region>.aliyuncs.com/ota/esp32c6/manifest.json
 *   联调：本机 python -m http.server，清单可放在项目根目录 ota/ 下
 */
#define OTA_MANIFEST_URL       "http://192.168.31.149:8000/ota/manifest.json"

/* 清单 / 下载相关尺寸与超时 */
#define OTA_MANIFEST_MAX_LEN   512
#define OTA_URL_MAX_LEN        256
#define OTA_VERSION_MAX_LEN    24
#define OTA_AES_KEY_LEN        16
#define OTA_AES_IV_LEN         16
#define OTA_DEFAULT_CHUNK_SIZE 4096
#define OTA_CHUNK_MAX_SIZE     16384
#define OTA_CHUNK_RETRY        3
#define OTA_HTTP_TIMEOUT_MS    15000

/* 按键检测参数 */
#define OTA_TRIGGER_GPIO       GPIO_NUM_9
#define OTA_SCAN_INTERVAL_MS   10      /* 扫描周期：每 10ms 采样一次电平（对应 TIM10 的 10ms 中断） */
#define OTA_DEBOUNCE_CNT       3       /* 去抖：连续 3 次读到相同电平才确认（=30ms） */
#define OTA_LONG_PRESS_MS      3000    /* 长按阈值：按住超过 3 秒，释放时判为长按 */

/* 按键事件（与 train1 的 KEY_EVENT_* 对齐） */
#define OTA_KEY_EVENT_NONE         0   /* 无事件 */
#define OTA_KEY_EVENT_PRESS        1   /* 按下确认（进入 PRESSED 瞬间） */
#define OTA_KEY_EVENT_SHORT_PRESS  2   /* 短按（释放时判定） */
#define OTA_KEY_EVENT_LONG_PRESS   3   /* 长按（释放时判定） */

/* 按键状态机状态（与 train1 的 KeyState_t 对齐） */
typedef enum {
    OTA_KEY_STATE_IDLE,     /* 空闲 */
    OTA_KEY_STATE_DEBOUNCE, /* 消抖确认中 */
    OTA_KEY_STATE_PRESSED,  /* 已确认按下 */
    OTA_KEY_STATE_RELEASE   /* 释放检测中 */
} ota_key_state_t;

/* 按键上下文（与 train1 的 Key_t 对齐） */
typedef struct {
    ota_key_state_t state;           /* 状态机当前状态 */
    uint8_t         debounce_count;  /* 消抖计数：同一电平连续扫描次数，>=3(=30ms)才确认 */
    uint64_t        press_start_ms;  /* 按下确认时刻的毫秒计数，用于算按压时长 */
    uint8_t         event_flag;      /* 事件信箱：扫描置位，消费者读后清 0 */
} ota_key_t;

static ota_key_t s_ota_key = { .state = OTA_KEY_STATE_IDLE, .event_flag = OTA_KEY_EVENT_NONE };

/* 解析出来的 OTA 清单 */
typedef struct {
    char     version[OTA_VERSION_MAX_LEN];
    uint32_t size;                      /* 明文固件大小（字节） */
    uint32_t crc32;                     /* 明文固件 CRC32 */
    uint8_t  aes_key[OTA_AES_KEY_LEN];  /* AES-128 密钥 */
    uint8_t  aes_iv[OTA_AES_IV_LEN];    /* CTR 初始计数器块 */
    uint32_t chunk_size;                /* 分片大小（16 的倍数） */
    char     url[OTA_URL_MAX_LEN];      /* 固件分片的下载地址 */
} ota_manifest_t;

/* 清单 JSON 的接收缓冲（放静态区，不占任务栈） */
static char s_manifest_json[OTA_MANIFEST_MAX_LEN];

/* ══════════════════════════════════════════════════════════════════════════
 *  按键消抖状态机（4 状态）
 * ══════════════════════════════════════════════════════════════════════════ */

/*
 * 单次按键扫描（移植自 train1 的 ProcessKey）。
 *
 * 状态机（4 状态，标准消抖）：
 *   IDLE ──读到低──> DEBOUNCE ──连续3次低──> PRESSED（记录 press_start_ms，置 PRESS 事件）
 *   DEBOUNCE ──读到高──> IDLE（抖动，作废）
 *   PRESSED ──读到高──> RELEASE（先进释放消抖，不直接判事件）
 *   RELEASE ──连续3次高──> 用 duration 判 SHORT/LONG_PRESS，回 IDLE
 *   RELEASE ──又读到低──> PRESSED（又按回去了）
 *
 * 长按/短按在「释放时」判定：duration = 当前毫秒 - press_start_ms，
 * duration > OTA_LONG_PRESS_MS 判长按，否则短按。事件写入 event_flag 信箱。
 */
static void ota_key_process(void)
{
    int level = gpio_get_level(OTA_TRIGGER_GPIO);   /* 0=按下(接GND)，1=释放 */

    switch (s_ota_key.state) {
    case OTA_KEY_STATE_IDLE:
        if (level == 0) {
            s_ota_key.state = OTA_KEY_STATE_DEBOUNCE;
            s_ota_key.debounce_count = 0;
        }
        break;

    case OTA_KEY_STATE_DEBOUNCE:        /* 按下消抖 */
        if (level == 0) {
            if (++s_ota_key.debounce_count >= OTA_DEBOUNCE_CNT) {
                s_ota_key.state = OTA_KEY_STATE_PRESSED;
                s_ota_key.press_start_ms = esp_timer_get_time() / 1000;
                s_ota_key.event_flag = OTA_KEY_EVENT_PRESS;
            }
        } else {
            s_ota_key.state = OTA_KEY_STATE_IDLE;   /* 抖动，作废 */
            s_ota_key.debounce_count = 0;
        }
        break;

    case OTA_KEY_STATE_PRESSED:         /* 已确认按下，检测释放 */
        if (level == 1) {
            s_ota_key.debounce_count = 0;
            s_ota_key.state = OTA_KEY_STATE_RELEASE;    /* 先进释放消抖 */
        }
        break;

    case OTA_KEY_STATE_RELEASE:         /* 释放消抖：连续3次为高才确认释放 */
        if (level == 1) {
            if (++s_ota_key.debounce_count >= OTA_DEBOUNCE_CNT) {
                uint64_t duration = esp_timer_get_time() / 1000 - s_ota_key.press_start_ms;
                s_ota_key.event_flag = (duration > OTA_LONG_PRESS_MS)
                                     ? OTA_KEY_EVENT_LONG_PRESS : OTA_KEY_EVENT_SHORT_PRESS;
                s_ota_key.state = OTA_KEY_STATE_IDLE;
            }
        } else {
            s_ota_key.state = OTA_KEY_STATE_PRESSED;    /* 又按回去了 */
            s_ota_key.debounce_count = 0;
        }
        break;
    }
}

/*
 * OTA 任务主体：以固定周期（10ms）扫描按键状态机，消费事件。
 *
 * 移植自 train1 的 key_scan_tim_ini + TIM1_UP_TIM10_IRQHandler 结构：
 *   - train1 用 TIM10 的 10ms 中断调 ProcessKey + 消费事件；
 *   - 这里用 FreeRTOS 任务的 vTaskDelay(10ms) 周期等价实现。
 *
 * 消费到 LONG_PRESS 事件 → 执行 OTA 升级；成功则重启（不返回），
 * 失败则回到扫描循环，不影响低功耗主线。
 */
void ota_task(void *pvParameter)
{
    (void)pvParameter;
    ESP_LOGI(TAG, "OTA task ready, scanning button (long press %dms) ...", OTA_LONG_PRESS_MS);

    for (;;) {
        /* 每 10ms 推进一次按键状态机（等价 train1 的 TIM10 中断扫描） */
        ota_key_process();

        /* 消费事件信箱 */
        if (s_ota_key.event_flag == OTA_KEY_EVENT_LONG_PRESS) {
            s_ota_key.event_flag = OTA_KEY_EVENT_NONE;   /* 消费事件 */
            ESP_LOGI(TAG, "Long press detected, starting OTA upgrade ...");
            ota_check_and_upgrade();
        } else if (s_ota_key.event_flag == OTA_KEY_EVENT_SHORT_PRESS) {
            s_ota_key.event_flag = OTA_KEY_EVENT_NONE;   /* 消费事件 */
            ESP_LOGW(TAG, "Short press detected, OTA cancelled");
        }

        vTaskDelay(pdMS_TO_TICKS(OTA_SCAN_INTERVAL_MS));
    }
}

/* ══════════════════════════════════════════════════════════════════════════
 *  OTA 工具：HEX 转换 / 清单解析 / HTTP / AES-CTR
 * ══════════════════════════════════════════════════════════════════════════ */

/* 解析十六进制字符，失败返回 -1 */
static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* 把 2*out_len 个十六进制字符转成二进制；长度或字符不对返回 false */
static bool hex_to_bytes(const char *hex, uint8_t *out, size_t out_len)
{
    if (hex == NULL || strlen(hex) != out_len * 2) {
        return false;
    }
    for (size_t i = 0; i < out_len; i++) {
        int hi = hex_nibble(hex[2 * i]);
        int lo = hex_nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

/*
 * 解析 OTA 清单 JSON。
 * 清单示例（部署在阿里云 OSS 上）：
 *   {
 *     "version":  "1.2.0",
 *     "size":     1048576,
 *     "crc32":    "1a2b3c4d",
 *     "url":      "https://<bucket>.oss-cn-<region>.aliyuncs.com/ota/esp32c6/app.bin.aes",
 *     "aes_key":  "00112233445566778899aabbccddeeff",
 *     "aes_iv":   "000102030405060708090a0b0c0d0e0f",
 *     "chunk_size": 4096
 *   }
 * 任何字段缺失/非法都返回 false，绝不瞎猜。
 */
static bool ota_parse_manifest(const char *json, ota_manifest_t *m)
{
    bool ok = false;

    memset(m, 0, sizeof(*m));
    m->chunk_size = OTA_DEFAULT_CHUNK_SIZE;

    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGE(TAG, "manifest: JSON parse failed");
        return false;
    }

    do {
        cJSON *it;

        it = cJSON_GetObjectItem(root, "version");
        if (!cJSON_IsString(it) || it->valuestring == NULL) {
            ESP_LOGE(TAG, "manifest: missing version");
            break;
        }
        strlcpy(m->version, it->valuestring, sizeof(m->version));

        it = cJSON_GetObjectItem(root, "size");
        if (!cJSON_IsNumber(it) || it->valuedouble <= 0) {
            ESP_LOGE(TAG, "manifest: invalid size");
            break;
        }
        m->size = (uint32_t)it->valuedouble;

        it = cJSON_GetObjectItem(root, "crc32");
        if (!cJSON_IsString(it) || it->valuestring == NULL || strlen(it->valuestring) != 8) {
            ESP_LOGE(TAG, "manifest: invalid crc32");
            break;
        }
        char *endp = NULL;
        unsigned long crc = strtoul(it->valuestring, &endp, 16);
        if (endp == it->valuestring || *endp != '\0') {
            ESP_LOGE(TAG, "manifest: crc32 not hex");
            break;
        }
        m->crc32 = (uint32_t)crc;

        it = cJSON_GetObjectItem(root, "url");
        if (!cJSON_IsString(it) || it->valuestring == NULL ||
            strlen(it->valuestring) >= sizeof(m->url)) {
            ESP_LOGE(TAG, "manifest: invalid url");
            break;
        }
        strlcpy(m->url, it->valuestring, sizeof(m->url));

        it = cJSON_GetObjectItem(root, "aes_key");
        if (!cJSON_IsString(it) || !hex_to_bytes(it->valuestring, m->aes_key, OTA_AES_KEY_LEN)) {
            ESP_LOGE(TAG, "manifest: invalid aes_key (need 32 hex chars)");
            break;
        }

        it = cJSON_GetObjectItem(root, "aes_iv");
        if (!cJSON_IsString(it) || !hex_to_bytes(it->valuestring, m->aes_iv, OTA_AES_IV_LEN)) {
            ESP_LOGE(TAG, "manifest: invalid aes_iv (need 32 hex chars)");
            break;
        }

        it = cJSON_GetObjectItem(root, "chunk_size");
        if (it != NULL) {
            if (!cJSON_IsNumber(it)) {
                ESP_LOGE(TAG, "manifest: chunk_size not number");
                break;
            }
            uint32_t cs = (uint32_t)it->valuedouble;
            /* 分片必须是 16 的倍数（AES 块对齐），且不能超过内存上限 */
            if (cs == 0 || cs > OTA_CHUNK_MAX_SIZE || (cs % 16u) != 0) {
                ESP_LOGE(TAG, "manifest: invalid chunk_size %u", (unsigned)cs);
                break;
            }
            m->chunk_size = cs;
        }

        ok = true;
    } while (0);

    cJSON_Delete(root);
    return ok;
}

/*
 * HTTP 事件回调：打印下载过程中的各阶段事件，方便观察（仅用于清单请求）。
 */
static esp_err_t ota_http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id) {
    case HTTP_EVENT_ERROR:
        ESP_LOGD(TAG, "HTTP_EVENT_ERROR");
        break;
    case HTTP_EVENT_ON_CONNECTED:
        ESP_LOGD(TAG, "HTTP_EVENT_ON_CONNECTED");
        break;
    case HTTP_EVENT_HEADER_SENT:
        ESP_LOGD(TAG, "HTTP_EVENT_HEADER_SENT");
        break;
    case HTTP_EVENT_ON_HEADER:
        ESP_LOGD(TAG, "HTTP_EVENT_ON_HEADER, key=%s, value=%s", evt->header_key, evt->header_value);
        break;
    case HTTP_EVENT_ON_DATA:
        ESP_LOGD(TAG, "HTTP_EVENT_ON_DATA, len=%d", evt->data_len);
        break;
    case HTTP_EVENT_ON_FINISH:
        ESP_LOGD(TAG, "HTTP_EVENT_ON_FINISH");
        break;
    case HTTP_EVENT_DISCONNECTED:
        ESP_LOGD(TAG, "HTTP_EVENT_DISCONNECTED");
        break;
    case HTTP_EVENT_REDIRECT:
        ESP_LOGD(TAG, "HTTP_EVENT_REDIRECT");
        break;
    }
    return ESP_OK;
}

/*
 * GET 一个小文本资源（OTA 清单）到 out 缓冲区。
 * 返回读到的字节数；失败返回 -1。
 */
static int ota_http_get_text(const char *url, char *out, size_t out_size)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .method = HTTP_METHOD_GET,
        .event_handler = ota_http_event_handler,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        ESP_LOGE(TAG, "manifest: http client init failed");
        return -1;
    }

    int total = -1;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err == ESP_OK) {
        esp_http_client_fetch_headers(client);
        int status = esp_http_client_get_status_code(client);
        if (status == 200) {
            total = 0;
            while (total < (int)out_size - 1) {
                int n = esp_http_client_read(client, out + total, (int)(out_size - 1 - (size_t)total));
                if (n <= 0) {
                    break;
                }
                total += n;
            }
            out[total] = '\0';
        } else {
            ESP_LOGE(TAG, "manifest: HTTP status=%d", status);
        }
        esp_http_client_close(client);
    } else {
        ESP_LOGE(TAG, "manifest: connect failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    return total;
}

/*
 * 下载 1 个分片（HTTP Range 请求）：
 *   GET url，请求头 Range: bytes=offset-(offset+len-1)
 *   成功（读到恰好 len 字节）返回 0，否则返回 -1。
 *
 * 说明：
 *   - 服务器支持 Range 时回 206 Partial Content；
 *   - offset==0 时 200 也接受（有些简单服务器忽略 Range 直接整包返回，首片能读对）；
 *   - offset>0 若仍回 200 说明服务器没按 Range 返回，数据会错位，直接判失败。
 */
static int ota_http_get_chunk(const char *url, uint32_t offset, uint8_t *buf, uint32_t len)
{
    char range[48];
    snprintf(range, sizeof(range), "bytes=%u-%u",
             (unsigned)offset, (unsigned)(offset + len - 1));

    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .method = HTTP_METHOD_GET,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return -1;
    }

    int ret = -1;
    esp_http_client_set_header(client, "Range", range);

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "chunk @%u: connect failed: %s", (unsigned)offset, esp_err_to_name(err));
    } else {
        esp_http_client_fetch_headers(client);
        int status = esp_http_client_get_status_code(client);
        if (status == 206 || (status == 200 && offset == 0)) {
            uint32_t got = 0;
            while (got < len) {
                int n = esp_http_client_read(client, (char *)buf + got, (int)(len - got));
                if (n <= 0) {
                    break;
                }
                got += (uint32_t)n;
            }
            if (got == len) {
                ret = 0;
            } else {
                ESP_LOGW(TAG, "chunk @%u: short read %u/%u",
                         (unsigned)offset, (unsigned)got, (unsigned)len);
            }
        } else {
            ESP_LOGW(TAG, "chunk @%u: HTTP status=%d", (unsigned)offset, status);
        }
        esp_http_client_close(client);
    }

    esp_http_client_cleanup(client);
    return ret;
}

/*
 * 把 128 位大端计数器往前推 blocks 个块（AES-CTR 的计数器块 = IV + 块号）。
 * 每片下载都要把 IV 推到该片起始位置，才能独立解密这个分片。
 */
static void ota_ctr_seek(uint8_t ctr[16], uint32_t blocks)
{
    uint32_t carry = blocks;
    for (int i = 15; i >= 0 && carry > 0; i--) {
        uint32_t sum = (uint32_t)ctr[i] + (carry & 0xFFu);
        ctr[i] = (uint8_t)(sum & 0xFFu);
        carry = (carry >> 8) + (sum >> 8);
    }
}

/*
 * 解密一个分片：offset 必须按 16 字节对齐（chunk_size 与分片起点都按块对齐）。
 * 原地解密（in == out），不额外分配内存。
 */
static void ota_aes_ctr_decrypt_chunk(mbedtls_aes_context *aes, const uint8_t iv[16],
                                      uint32_t offset, uint8_t *buf, uint32_t len)
{
    uint8_t ctr[16];
    uint8_t stream_block[16] = { 0 };
    size_t  nc_off = 0;

    memcpy(ctr, iv, sizeof(ctr));
    ota_ctr_seek(ctr, offset / 16u);
    mbedtls_aes_crypt_ctr(aes, (size_t)len, &nc_off, ctr, stream_block, buf, buf);
}

/* ══════════════════════════════════════════════════════════════════════════
 *  分片下载：优先 Range 分片（阿里云 OSS），服务器不支持 Range 时退化为流式切片
 * ══════════════════════════════════════════════════════════════════════════ */

/* 分片处理上下文：下载到一片 → 解密 → 累计 CRC32 → 写入分区 */
typedef struct {
    const ota_manifest_t *m;
    mbedtls_aes_context  *aes;
    esp_ota_handle_t      handle;
    uint8_t              *buf;
    uint32_t              crc;
    uint32_t              written;
} ota_sink_t;

/* 处理一片：AES-128-CTR 解密 → 累计 CRC32（明文）→ 写入空闲分区 */
static esp_err_t ota_process_chunk(ota_sink_t *sink, uint32_t offset, uint32_t len)
{
    ota_aes_ctr_decrypt_chunk(sink->aes, sink->m->aes_iv, offset, sink->buf, len);
    sink->crc = esp_rom_crc32_le(sink->crc, sink->buf, len);

    esp_err_t err = esp_ota_write(sink->handle, sink->buf, len);
    if (err == ESP_OK) {
        sink->written += len;
        ESP_LOGI(TAG, "chunk ok: %u/%u bytes (%u%%)",
                 (unsigned)sink->written, (unsigned)sink->m->size,
                 (unsigned)((sink->written * 100u) / sink->m->size));
    }
    return err;
}

/*
 * 探测服务器是否支持 HTTP Range：
 *   GET 带 Range: bytes=0-0，返回 206 = 支持（阿里云 OSS 等）；
 *   返回 200 = 不支持（例如本地 python -m http.server 会忽略 Range 整包返回）。
 */
static bool ota_http_range_supported(const char *url)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .method = HTTP_METHOD_GET,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return false;
    }

    bool ok = false;
    esp_http_client_set_header(client, "Range", "bytes=0-0");
    if (esp_http_client_open(client, 0) == ESP_OK) {
        esp_http_client_fetch_headers(client);
        ok = (esp_http_client_get_status_code(client) == 206);
        esp_http_client_close(client);
    }

    esp_http_client_cleanup(client);
    return ok;
}

/*
 * 方式 A：Range 分片下载（每片一个独立请求 + 失败重试）。
 *   - 每片单独请求，弱网下失败只重试这一片；
 *   - 服务端每片都能独立失败/重试，适合阿里云 OSS 这类支持 Range 的对象存储。
 */
static bool ota_download_by_range(ota_sink_t *sink)
{
    const ota_manifest_t *m = sink->m;
    uint32_t offset = 0;

    while (offset < m->size) {
        uint32_t len = m->size - offset;
        if (len > m->chunk_size) {
            len = m->chunk_size;
        }

        bool got = false;
        for (int attempt = 1; attempt <= OTA_CHUNK_RETRY && !got; attempt++) {
            if (ota_http_get_chunk(m->url, offset, sink->buf, len) == 0) {
                got = true;
            } else {
                ESP_LOGW(TAG, "chunk @%u attempt %d/%d failed",
                         (unsigned)offset, attempt, OTA_CHUNK_RETRY);
                vTaskDelay(pdMS_TO_TICKS(200));
            }
        }
        if (!got) {
            ESP_LOGE(TAG, "OTA aborted: chunk @%u download failed", (unsigned)offset);
            return false;
        }

        if (ota_process_chunk(sink, offset, len) != ESP_OK) {
            return false;
        }

        offset += len;
    }

    return true;
}

/*
 * 方式 B：单连接流式切片（服务器不支持 Range 时的回退，如本地联调）。
 *   一次 GET 下载整包，按 chunk_size 从流里读满一片就处理一片
 *   （同样的解密/CRC32/写入流程，只是不从服务端分片）。
 */
static bool ota_download_by_stream(ota_sink_t *sink)
{
    const ota_manifest_t *m = sink->m;

    esp_http_client_config_t cfg = {
        .url = m->url,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .method = HTTP_METHOD_GET,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return false;
    }

    bool ok = false;
    if (esp_http_client_open(client, 0) == ESP_OK) {
        esp_http_client_fetch_headers(client);
        if (esp_http_client_get_status_code(client) == 200) {
            uint32_t offset = 0;
            ok = true;
            while (offset < m->size && ok) {
                uint32_t len = m->size - offset;
                if (len > m->chunk_size) {
                    len = m->chunk_size;
                }

                uint32_t got = 0;
                while (got < len) {
                    int n = esp_http_client_read(client, (char *)sink->buf + got,
                                                 (int)(len - got));
                    if (n <= 0) {
                        break;
                    }
                    got += (uint32_t)n;
                }
                if (got != len) {
                    ESP_LOGE(TAG, "stream read @%u short: %u/%u",
                             (unsigned)offset, (unsigned)got, (unsigned)len);
                    ok = false;
                    break;
                }

                if (ota_process_chunk(sink, offset, len) != ESP_OK) {
                    ok = false;
                    break;
                }

                offset += len;
            }
        } else {
            ESP_LOGE(TAG, "stream: HTTP status=%d", esp_http_client_get_status_code(client));
        }
        esp_http_client_close(client);
    } else {
        ESP_LOGE(TAG, "stream: connect failed");
    }

    esp_http_client_cleanup(client);
    return ok;
}

/* ══════════════════════════════════════════════════════════════════════════
 *  对外入口：一次云端 OTA 升级
 * ══════════════════════════════════════════════════════════════════════════ */

/*
 * 触发一次云端 OTA 升级（对外入口）。
 * 成功后不返回（内部 esp_restart）；失败返回，调用方（ota_task）继续扫描按键。
 */
void ota_check_and_upgrade(void)
{
    ota_manifest_t manifest;
    mbedtls_aes_context aes;
    bool aes_inited = false;
    uint8_t *chunk_buf = NULL;
    esp_ota_handle_t ota_handle = 0;
    bool ota_started = false;
    const esp_partition_t *part = NULL;
    bool success = false;

    ESP_LOGI(TAG, "Starting cloud OTA upgrade ...");

    /* 连 WiFi（复用 net 组件，内部完成 NVS 初始化），失败则放弃本次升级 */
    if (net_connect() != ESP_OK) {
        ESP_LOGE(TAG, "OTA aborted: WiFi connect failed");
        return;
    }

    do {
        /* ── 1. 拉取 OTA 清单 ── */
        int mlen = ota_http_get_text(OTA_MANIFEST_URL, s_manifest_json, sizeof(s_manifest_json));
        if (mlen <= 0) {
            ESP_LOGE(TAG, "OTA aborted: manifest download failed");
            break;
        }
        ESP_LOGI(TAG, "Manifest downloaded (%d bytes)", mlen);

        if (!ota_parse_manifest(s_manifest_json, &manifest)) {
            ESP_LOGE(TAG, "OTA aborted: manifest invalid");
            break;
        }
        ESP_LOGI(TAG, "Manifest ok: version=%s size=%u crc32=%08x chunk=%u",
                 manifest.version, (unsigned)manifest.size,
                 (unsigned)manifest.crc32, (unsigned)manifest.chunk_size);

        /* ── 2. 选空闲 OTA 分区（A/B 双分区：运行 ota_0 时选 ota_1，反之亦然）── */
        part = esp_ota_get_next_update_partition(NULL);
        if (part == NULL) {
            ESP_LOGE(TAG, "OTA aborted: no idle OTA partition");
            break;
        }
        if (manifest.size == 0 || manifest.size > part->size) {
            ESP_LOGE(TAG, "OTA aborted: image size %u > partition <%s> size %u",
                     (unsigned)manifest.size, part->label, (unsigned)part->size);
            break;
        }
        ESP_LOGI(TAG, "Writing to idle partition <%s> at offset 0x%x",
                 part->label, (unsigned)part->address);

        /* ── 3. 打开 OTA 写入句柄（会先擦除目标分区）── */
        esp_err_t err = esp_ota_begin(part, manifest.size, &ota_handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
            break;
        }
        ota_started = true;

        /* ── 4. 分片下载 + AES 解密 + 累计 CRC32 + 写入分区 ── */
        chunk_buf = (uint8_t *)malloc(manifest.chunk_size);
        if (chunk_buf == NULL) {
            ESP_LOGE(TAG, "OTA aborted: out of memory (%u bytes)", (unsigned)manifest.chunk_size);
            break;
        }

        mbedtls_aes_init(&aes);
        aes_inited = true;
        if (mbedtls_aes_setkey_enc(&aes, manifest.aes_key, 128) != 0) {
            ESP_LOGE(TAG, "OTA aborted: AES setkey failed");
            break;
        }

        ota_sink_t sink = {
            .m       = &manifest,
            .aes     = &aes,
            .handle  = ota_handle,
            .buf     = chunk_buf,
            .crc     = 0,
            .written = 0,
        };

        bool dl_ok;
        if (ota_http_range_supported(manifest.url)) {
            ESP_LOGI(TAG, "download mode: HTTP Range chunks (%u bytes/chunk)",
                     (unsigned)manifest.chunk_size);
            dl_ok = ota_download_by_range(&sink);
        } else {
            /* 本地 python -m http.server 等不支持 Range，回退到单连接顺序切片 */
            ESP_LOGW(TAG, "server has no Range support, fallback to stream slicing");
            dl_ok = ota_download_by_stream(&sink);
        }

        if (!dl_ok) {
            break;
        }

        /* ── 5. 整包 CRC32 校验 ── */
        if (sink.crc != manifest.crc32) {
            ESP_LOGE(TAG, "OTA aborted: crc32 mismatch (got %08x, expect %08x)",
                     (unsigned)sink.crc, (unsigned)manifest.crc32);
            break;
        }
        ESP_LOGI(TAG, "crc32 ok: %08x", (unsigned)sink.crc);

        /* ── 6. 结束写入（esp_ota_end 内部会校验镜像）并切换启动分区 ── */
        err = esp_ota_end(ota_handle);
        ota_started = false;    /* esp_ota_end 之后句柄失效，不论成败 */
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
            break;
        }

        err = esp_ota_set_boot_partition(part);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
            break;
        }

        success = true;
    } while (0);

    /* ── 收尾：释放资源 / 失败时丢弃半截镜像 / 断网 ── */
    if (aes_inited) {
        mbedtls_aes_free(&aes);
    }
    if (chunk_buf != NULL) {
        free(chunk_buf);
    }
    if (!success && ota_started) {
        esp_ota_abort(ota_handle);
    }
    net_disconnect();   /* 无论成败都断网，释放功耗 */

    if (success) {
        ESP_LOGI(TAG, "OTA success, rebooting into new firmware ...");
        esp_restart();  /* 重启以运行新固件，不会返回 */
    } else {
        ESP_LOGW(TAG, "OTA failed, keep running current firmware (low-power main line unaffected)");
    }
}
