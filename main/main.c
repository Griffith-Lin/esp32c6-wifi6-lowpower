//flash大小是16mb


/*
 * main.c —— 应用层入口
 *
 * 职责：负责组装各模块并启动主流程和初始化驱动层，不写具体业务逻辑（那是应用层干的事）。
 * 业务状态机（唤醒判断、读传感器、睡眠策略）在 app.c 中。
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"

#include "app.h"
#include "ld-1040.h"
#include "rd_03E.h"
#include "ota.h"

/* OTA 触发按键：内部上拉，按键按下拉低 → 下降沿触发中断 */
#define OTA_TRIGGER_GPIO   GPIO_NUM_9

/* GPIO 中断服务程序：只做轻量操作（发任务通知），立即返回 */
static void IRAM_ATTR ota_trigger_isr(void *arg)
{
    ota_notify_from_isr();
}

/*
 * 初始化 OTA 触发按键：
 *   - GPIO9 输入 + 内部上拉（平时高，按键按下拉低）
 *   - 使能下降沿中断，注册 ISR
 */
static void ota_trigger_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << OTA_TRIGGER_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_NEGEDGE,   /* 下降沿触发（高→低） */
    };
    gpio_config(&io_conf);

    /* 注册中断服务程序 */
    gpio_install_isr_service(0);
    gpio_isr_handler_add(OTA_TRIGGER_GPIO, ota_trigger_isr, NULL);

    ESP_LOGI("main", "OTA trigger on GPIO%d (falling edge) ready", OTA_TRIGGER_GPIO);
}

void app_main(void)
{
    /* 初始化驱动层 */
    ld_1040_init();
    rd_03e_init();

    /* 初始化 OTA 触发按键（IO9 下降沿中断） */
    ota_trigger_init();

    /* 创建 OTA 任务：阻塞等待 IO9 触发，收到后执行升级 */
    xTaskCreate(ota_task, "ota_task", 8192, NULL, 5, NULL);

    /*进入应用层状态机*/
    app_run();
}
