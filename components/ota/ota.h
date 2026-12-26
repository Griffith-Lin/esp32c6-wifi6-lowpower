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
 * OTA 任务主体：以固定周期扫描按键状态机（长按触发 OTA）。
 *   - 每 10ms 扫描一次按键电平，通过 4 状态消抖状态机检测长按/短按。
 *   - 长按（超过 3 秒，释放时判定）→ 执行一次 OTA 升级。
 *   - 升级成功 → 内部 esp_restart()，不会返回。
 *   - 升级失败 → 回到扫描循环，不影响低功耗主线。
 *
 * 该任务由 main.c 创建。按键检测方案移植自 train1 的 ProcessKey 状态机。
 */
void ota_task(void *pvParameter);

#endif /* OTA_H */
