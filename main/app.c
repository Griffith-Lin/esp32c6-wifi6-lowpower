/*
 * 应用层：业务状态机（什么时候醒、醒来做什么、什么时候再睡）
 *
 * 本模块只负责「编排」，不触碰硬件实现细节：
 *   - 唤醒源如何配置，交给服务层（当前尚未抽出，暂由本模块直接调平台 API）
 *   - 传感器如何读，交给驱动层 ld_1040
 */

#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_sleep.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ld-1040.h"

static const char *TAG = "app";//标签名，方便查看

/* 雷达唤醒引脚（LD1040 输出，检测到人体拉高） */
#define RADAR_WAKEUP_GPIO       GPIO_NUM_3
#define RADAR_WAKEUP_PIN_MASK   (1ULL << RADAR_WAKEUP_GPIO)

/* GPIO3 回落（无人）后，持续保持低电平多久才重新入睡（微秒） */
#define RADAR_IDLE_SLEEP_US     (10 * 1000 * 1000)   // 10 秒

//雷达唤醒时的业务
static void app_handle_radar_wakeup(void)
{
    if (ld_1040_is_person_detected()) {
        ESP_LOGI(TAG, "Person detected by LD1040");
        /* TODO: 后续在这里接入上报逻辑（WiFi/数据上报） */
    } else {
        ESP_LOGI(TAG, "Woken but no person detected");
    }
}

//配置唤醒源
static void app_setup_radar_wakeup(void)
{
    /* GPIO3 出现高电平时唤醒*/
    ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup(RADAR_WAKEUP_PIN_MASK, ESP_EXT1_WAKEUP_ANY_HIGH));
    ESP_LOGI(TAG, "EXT1 wakeup enabled on GPIO%d (any high)", RADAR_WAKEUP_GPIO);
}

//等待 GPIO3 回落（人离开），并从回落起持续低电平满 10 秒后入睡
static void app_wait_for_idle_then_sleep(void)
{
    /* 先等 GPIO3 回落到低电平（人离开），否则一直等 */
    while (ld_1040_is_person_detected()) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    ESP_LOGI(TAG, "GPIO3 low (person left), start idle timer");

    /* 从回落那一刻起，持续监测：保持低电平满 10 秒才睡，期间拉高则重新计时 */
    int64_t idle_start = esp_timer_get_time();
    while (1) {
        if (ld_1040_is_person_detected()) {
            /* 又有人，重置计时 */
            ESP_LOGI(TAG, "Person again, reset idle timer");
            idle_start = esp_timer_get_time();
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if ((esp_timer_get_time() - idle_start) >= RADAR_IDLE_SLEEP_US) {
            break;   /* 持续 10 秒低电平，可以睡了 */
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    ESP_LOGI(TAG, "Idle 10s, going to sleep");
}

void app_run(void)
{
    /*根据唤醒原因分发（业务骨架） */
    switch (esp_sleep_get_wakeup_cause()) {
    case ESP_SLEEP_WAKEUP_EXT1:
        app_handle_radar_wakeup();
        break;
    default:
        /* 上电首次启动，无唤醒原因 */
        ESP_LOGI(TAG, "Cold boot");
        break;
    }

    /* 等 GPIO3 回落并持续 10 秒无人，再入睡 */
    app_wait_for_idle_then_sleep();

    /* 只用配置一次唤醒源（GPIO3 电平唤醒） */
    app_setup_radar_wakeup();

    /* 进入 deep sleep */
    ESP_LOGI(TAG, "Entering deep sleep ...");
    esp_deep_sleep_start();
}
