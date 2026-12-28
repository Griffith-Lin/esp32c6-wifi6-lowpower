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
#include "rd_03E.h"
#include "net.h"

static const char *TAG = "app";//标签名，方便查看

/* 雷达唤醒引脚（LD1040 输出，检测到人体拉高） */
#define RADAR_WAKEUP_GPIO       GPIO_NUM_3
#define RADAR_WAKEUP_PIN_MASK   (1ULL << RADAR_WAKEUP_GPIO)

/* GPIO3 回落（无人）后，持续保持低电平多久才重新入睡（微秒） */
#define RADAR_IDLE_SLEEP_US     (10 * 1000 * 1000)   // 10 秒

/*
 * 识别到手势后的业务动作（占位）。
 *
 * 这里是「手势 → 动作」的唯一落点：以后无论是要上报、控制 GPIO、切状态还是
 * 提前入睡，都只需改这一个函数，其余解析流程无需变动。
 */
static void app_on_gesture_detected(const rd_03e_target_t *target)
{
    /* TODO: 在这里写「识别到手势后要做什么」 */
    ESP_LOGI(TAG, "GESTURE DETECTED: distance=%u cm",
             (unsigned)target->distance_cm);
}

/*
 * 解析雷达返回的数据（一次调用消费 UART 缓冲里当前所有完整帧）。
 *
 * 设计要点：
 *   1) rd_03e_get_target() 本身是非阻塞的：每次把缓冲里所有字节喂给帧解析状态机，
 *      解析出一帧就拿到一帧，缓冲读空即返回。因此本函数不会阻塞、不会忙等。
 *   2) 解析到「有手势」的帧（gesture == RD_03E_GESTURE_DETECTED）时，回调
 *      app_on_gesture_detected() 执行对应动作。
 */
static void app_poll_radar(void)
{
    rd_03e_target_t target;

    while (rd_03e_get_target(&target)) {
        /* 逐帧日志已关闭（避免刷屏），仅在识别到手势时打印业务日志 */
        if (target.gesture == RD_03E_GESTURE_DETECTED) {
            app_on_gesture_detected(&target);
        }
    }
}

/*
 * 运行心跳日志：每隔约  秒打印一条，证明系统在正常运转。
 *
 * 用 esp_timer_get_time() 判断距上次打印是否已满 1 秒（1e6 微秒），
 * 避免依赖某个固定循环节奏——无论上层以多快/多慢调用本函数，都稳定每秒输出一次。
 */
static void app_heartbeat(void)
{
    static int64_t s_last_beat_us = 0;

    int64_t now = esp_timer_get_time();
    if (now - s_last_beat_us >= 1 * 1000 * 1000 * 10) {
        s_last_beat_us = now;
        ESP_LOGI(TAG, "system running ...");
    }
}

//雷达唤醒时的业务
static void app_handle_radar_wakeup(void)
{
    if (ld_1040_is_person_detected()) {
        ESP_LOGI(TAG, "Person detected by LD1040");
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
        app_poll_radar();                       /* 唤醒期间持续解析雷达数据 */
        app_heartbeat();                        /* 每秒输出一条运行心跳 */
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    ESP_LOGI(TAG, "GPIO3 low (person left), start idle timer");

    /* 从回落那一刻起，持续监测：保持低电平满 10 秒才睡，期间拉高则重新计时 */
    int64_t idle_start = esp_timer_get_time();
    while (1) {
        app_poll_radar();                       /* 唤醒期间持续解析雷达数据 */
        app_heartbeat();                        /* 每秒输出一条运行心跳 */
        if (ld_1040_is_person_detected()) {
            /* 又有人，重置计时 */
            // ESP_LOGI(TAG, "Person again, reset idle timer");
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
    /* 唤醒即连网：进入业务前先建立 WiFi 连接（失败不阻断低功耗主线） */
    if (net_connect() != ESP_OK) {
        ESP_LOGW(TAG, "Wake-up WiFi connect failed, continue without network");
    }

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

    /* 用完即断网：入睡前断开 WiFi，释放功耗 */
    net_disconnect();

    /* 进入 deep sleep */
    ESP_LOGI(TAG, "Entering deep sleep ...");
    esp_deep_sleep_start();
}
