#ifndef OTA_H
#define OTA_H

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/*
 * OTA 升级组件（云端分片 OTA + CRC32 + AES-128）
 *
 * 职责：从云端（阿里云 OSS 上的 OTA 清单）下载新固件分片，解密、校验，
 *       写入空闲 OTA 分区，成功后切换启动分区并重启。
 *
 * 流程：
 *   1) 拉取 OTA 清单 JSON：version / size / crc32 / url / aes_key / aes_iv / chunk_size
 *   2) 选空闲分区（A/B 双分区：factory 兜底，ota_0 / ota_1 交替写入）
 *   3) HTTP Range 分片下载（每片独立请求，失败重试）
 *   4) 分片 AES-128-CTR 解密 → 累计 CRC32 → esp_ota_write 写入空闲分区
 *   5) 整包 CRC32 校验 → esp_ota_end 校验镜像 → esp_ota_set_boot_partition 切换 → 重启
 *   6) 失败：esp_ota_abort 丢弃半截镜像、断网返回，不重启、不影响低功耗主线
 *
 * 分层约定（与本项目 ld_1040、rd_03E 一致）：
 *   - 本组件只提供「触发一次升级」的机制（下载/解密/校验/写分区），
 *     不决定「何时触发」——那是应用层（main/app.c）的业务决策。
 *   - 头文件只暴露接口声明，不暴露实现依赖（如 esp_http_client.h / mbedtls）。
 */

/*
 * 触发一次云端 OTA 升级：
 *   - 连接 WiFi（复用 net 组件）
 *   - 拉取 OTA 清单
 *   - 分片下载、AES 解密、CRC32 校验、写入空闲 OTA 分区
 *   - 成功后调用 esp_restart() 重启（不会返回）
 *   - 失败则释放资源、断网并返回
 *
 * 注意：本函数内部会执行网络连接，若放在 deep sleep 低功耗主线中调用，
 *       会显著增加单次唤醒的功耗与耗时，请在合适的时机（如长按按键）调用。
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
