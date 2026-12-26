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

#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"

#include "ota.h"
#include "net.h"

static const char *TAG = "ota";

/* 固件下载地址（本地 HTTP 测试服务器，按需修改） */
#define OTA_FIRMWARE_URL  "http://192.168.31.149:8000/build/sample_project.bin"

/*
 * OTA 任务句柄：用于 GPIO 中断里通过任务通知唤醒本任务。
 * 在 ota_task() 内部赋值，ota_notify_from_isr() 里读取。
 */
static TaskHandle_t s_ota_task_handle = NULL;

/*
 * 从中断上下文触发 OTA 升级（供 GPIO ISR 调用）。
 * 仅向 ota_task 发送一个任务通知，微秒级返回，符合中断规范。
 */
void ota_notify_from_isr(void)
{
    if (s_ota_task_handle != NULL) {
        BaseType_t xHigherPriorityTaskWoken = pdFALSE;
        vTaskNotifyGiveFromISR(s_ota_task_handle, &xHigherPriorityTaskWoken);
        /* 若唤醒了更高优先级任务，则请求上下文切换 */
        portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    }
}

/*
 * OTA 任务主体：阻塞等待触发通知，收到后执行一次 OTA 升级。
 * 升级成功则重启（不返回）；失败则回到阻塞等待，不影响低功耗主线。
 */
void ota_task(void *pvParameter)
{
    /* 记录本任务句柄，供 ISR 发送通知 */
    s_ota_task_handle = xTaskGetCurrentTaskHandle();
    ESP_LOGI(TAG, "OTA task ready, waiting for trigger ...");

    while (1) {
        /* 阻塞等待通知（IO9 下降沿中断触发） */
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        ESP_LOGI(TAG, "OTA triggered by IO9, starting upgrade ...");

        /* 执行升级：成功则内部重启不返回；失败则回到循环继续等待 */
        ota_check_and_upgrade();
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
}
