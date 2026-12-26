#ifndef NET_H
#define NET_H

#include "esp_err.h"

/*
 * 网络连接组件（net）
 *
 * 职责：统一管理 WiFi 连接与断开，供应用层（app.c）和 OTA 组件（ota.c）复用。
 *
 * 设计要点：
 *   1) 本组件只提供「连网 / 断网」两个原子能力，不关心「为什么连、连上之后做什么」。
 *   2) esp_netif / esp_event_loop / esp_wifi 这类「只能初始化一次」的全局资源，
 *      全部收敛在本组件内部，避免各模块各自初始化导致冲突。
 *   3) 与本项目 ld_1040 / rd_03E / ota 一致，头文件只暴露接口，不暴露实现依赖。
 */

/*
 * 连接 WiFi（STA 模式）。
 *
 *   - 首次调用会完成 esp_netif / 事件循环 / esp_wifi 的初始化（只做一次）。
 *   - 发起连接后轮询等待拿到 IP（超时约 15 秒）。
 *   - 成功后关闭省电模式，保证吞吐率。
 *
 * 返回 ESP_OK 表示已连上 WiFi，否则返回 ESP_FAIL。
 */
esp_err_t net_connect(void);

/*
 * 断开 WiFi 并停止驱动，释放功耗。
 *
 *   - 调用 esp_wifi_disconnect() 断开连接。
 *   - 调用 esp_wifi_stop() 停止驱动，关闭射频，供 deep sleep 前省电使用。
 *
 * 该函数幂等：未连接时调用也安全。
 */
void net_disconnect(void);

#endif /* NET_H */
