#ifndef OTA_H
#define OTA_H

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/*
 * OTA 升级组件（最简版）
 *
 * 职责：从 HTTP 服务器下载新固件并写入空闲 OTA 分区，成功后重启。
 *
 * 分层约定（与本项目 ld_1040、rd_03E 一致）：
 *   - 本组件只提供「触发一次升级」的机制（下载/校验/写分区），
 *     不决定「何时触发」——那是应用层（main/app.c）的业务决策。
 *   - 头文件只暴露接口声明，不暴露实现依赖（如 esp_https_ota.h）。
 */

/*
 * 触发一次 OTA 升级检查与执行：
 *   - 连接 WiFi
 *   - 从配置的 URL 下载新固件
 *   - 校验并写入空闲 OTA 分区
 *   - 成功后调用 esp_restart() 重启（不会返回）
 *
 * 注意：本函数内部会执行网络连接，若放在 deep sleep 低功耗主线中调用，
 *       会显著增加单次唤醒的功耗与耗时，请在合适的时机（如冷启动）调用。
 */
void ota_check_and_upgrade(void);

/*
 * OTA 任务主体：阻塞等待「触发通知」，收到后执行一次 OTA 升级。
 *   - 升级成功 → 内部 esp_restart()，不会返回
 *   - 升级失败 → 重新回到阻塞等待，不影响低功耗主线
 *
 * 该任务由 main.c 创建，通过 ota_notify_from_isr() 从 GPIO 中断触发。
 */
void ota_task(void *pvParameter);

/*
 * 从中断上下文触发 OTA 升级（供 GPIO ISR 调用）。
 * 内部使用任务通知唤醒 ota_task，仅做轻量操作，符合中断规范。
 */
void ota_notify_from_isr(void);

#endif /* OTA_H */
