/*
 * OTA 升级组件（最简版）
 *
 * 功能：从 HTTP 服务器下载新固件，写入空闲 OTA 分区，成功后重启。
 *
 * 设计说明（当前阶段）：
 *   - 使用 esp_https_ota 组件，URL 以 http:// 开头时自动走明文 HTTP，
 *     方便本地测试（无需证书）。
 *   - 本组件独立于低功耗主线（app.c），仅提供 ota_check_and_upgrade() 入口，
 *     是否调用、何时调用由应用层决定。
 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"

#include "ota.h"
#include "net.h"

static const char *TAG = "ota";

/* 固件下载地址（本地 HTTP 测试服务器，按需修改） */
#define OTA_FIRMWARE_URL  "http://192.168.31.149:8000/build/sample_project.bin"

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

/*
 * HTTP 事件回调：打印下载过程中的各阶段事件，方便观察。
 * 这些事件与 OTA 主流程无关，仅用于调试。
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
 * 触发一次 OTA 升级（对外入口）。
 * 成功后不会返回（内部调用 esp_restart 重启）。
 */
void ota_check_and_upgrade(void)
{
    ESP_LOGI(TAG, "Starting OTA upgrade ...");

    /* 连 WiFi（复用 net 组件，内部会完成 NVS 初始化），失败则放弃本次升级 */
    if (net_connect() != ESP_OK) {
        ESP_LOGE(TAG, "OTA aborted: WiFi connect failed");
        return;
    }

    /* 组装 HTTP 客户端配置 */
    esp_http_client_config_t http_config = {
        .url = OTA_FIRMWARE_URL,
        .event_handler = ota_http_event_handler,
        .keep_alive_enable = true,
    };

    /* 组装 OTA 配置 */
    esp_https_ota_config_t ota_config = {
        .http_config = &http_config,
    };

    ESP_LOGI(TAG, "Downloading firmware from %s", OTA_FIRMWARE_URL);

    /* 一步完成：下载 + 校验 + 写入空闲 OTA 分区 + 更新 otadata */
    esp_err_t err = esp_https_ota(&ota_config);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "OTA success, rebooting ...");
        esp_restart();   /* 重启以运行新固件，不会返回 */
    } else {
        ESP_LOGE(TAG, "OTA failed: %s", esp_err_to_name(err));
    }

    /* 下载结束（无论成败），断开 WiFi，释放功耗，等待下一次触发 */
    net_disconnect();
}
