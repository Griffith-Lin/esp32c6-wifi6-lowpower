/*
 * 官方 deep_sleep 例程的最小化版本（仅 RTC 定时器唤醒）
 * 来源：ESP-IDF examples/system/deep_sleep
 * 目标：作为 µA 级低功耗基准，验证硬件与测量方法
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdio.h>
#include "esp_sleep.h"
#include "esp_log.h"

static const char *TAG = "deep_sleep";

void app_main(void)
{
    /* 仅启用 RTC 定时器唤醒，关闭所有 GPIO/EXT 唤醒源，以获得最低睡眠电流 */
    const int wakeup_time_sec = 20;
    printf("Enabling timer wakeup, %ds\n", wakeup_time_sec);
    ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(wakeup_time_sec * 1000000));

    ESP_LOGI(TAG, "Entering deep sleep ...");

    /* 进入 deep sleep */
    esp_deep_sleep_start();
}
