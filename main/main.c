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

/* OTA 触发按键：内部上拉，按键按下拉低。按键检测由 ota_task 状态机轮询完成 */
#define OTA_TRIGGER_GPIO   GPIO_NUM_9

/*
 * 初始化 OTA 触发按键：
 *   - GPIO9 输入 + 内部上拉（平时高，按键按下拉低）
 *   - 仅配置为输入，不注册中断；按键的去抖 + 长按判定由 ota_task 状态机轮询完成
 */
static void ota_trigger_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << OTA_TRIGGER_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,   /* 不用中断，改为状态机轮询 */
    };
    gpio_config(&io_conf);

    ESP_LOGI("main", "OTA trigger on GPIO%d ready (long press 3s, polled)", OTA_TRIGGER_GPIO);
}

void app_main(void)
{
    /* 初始化驱动层 */
    ld_1040_init();
    rd_03e_init();

    /* 初始化 OTA 触发按键（IO9 输入，状态机轮询检测长按） */
    ota_trigger_init();

    /* 创建 OTA 任务：持续轮询按键状态机，长按触发升级 */
    xTaskCreate(ota_task, "ota_task", 8192, NULL, 5, NULL);

    /*进入应用层状态机*/
    app_run();
}
