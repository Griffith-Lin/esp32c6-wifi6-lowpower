/*
 * 网络连接组件（net）实现。
 *
 * 统一管理 WiFi 连接/断开，供 app.c（唤醒即连、用完即断）与 ota.c（下载固件）复用。
 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "nvs_flash.h"

#include "net.h"

static const char *TAG = "net";

/* WiFi 凭据（本地测试用，正式项目应改用配网/NVS） */
#define NET_WIFI_SSID     "败家之眼"
#define NET_WIFI_PASSWORD "Tgs200410"

/* 连接超时时间（毫秒） */
#define NET_CONNECT_TIMEOUT_MS   40000

/*
 * 标记是否已做过全局初始化。
 * esp_netif_init() / esp_event_loop_create_default() / esp_wifi_init() 只能调用一次，
 * 用这个静态标志保证「首次连接时初始化，之后复用」。
 */
static bool s_net_inited = false;

/*
 * 连接 WiFi（STA 模式）。
 */
esp_err_t net_connect(void)
{
    /* ---- 首次调用时做全局初始化（只做一次） ---- */
    if (!s_net_inited) {
        /* NVS 必须先初始化：esp_wifi_init() 依赖 NVS 存储 WiFi 配置与校准数据 */
        esp_err_t err = nvs_flash_init();
        if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            ESP_ERROR_CHECK(nvs_flash_erase());
            err = nvs_flash_init();
        }
        ESP_ERROR_CHECK(err);

        ESP_ERROR_CHECK(esp_netif_init());
        ESP_ERROR_CHECK(esp_event_loop_create_default());

        esp_netif_create_default_wifi_sta();

        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&cfg));

        s_net_inited = true;
        ESP_LOGI(TAG, "WiFi init done");
    }

    /* ---- 配置 STA 模式与凭据 ---- */
    wifi_config_t wifi_cfg = { 0 };
    strlcpy((char *)wifi_cfg.sta.ssid, NET_WIFI_SSID, sizeof(wifi_cfg.sta.ssid));
    strlcpy((char *)wifi_cfg.sta.password, NET_WIFI_PASSWORD, sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to WiFi %s ...", NET_WIFI_SSID);
    ESP_ERROR_CHECK(esp_wifi_connect());   /* 只调用一次发起连接 */

    /* ---- 轮询等待拿到 IP（不重复调用 esp_wifi_connect） ---- */
    esp_netif_ip_info_t ip_info;
    int elapsed_ms = 0;
    while (elapsed_ms < NET_CONNECT_TIMEOUT_MS) {
        if (esp_netif_get_ip_info(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), &ip_info) == ESP_OK &&
            ip_info.ip.addr != 0) {
            ESP_LOGI(TAG, "WiFi connected, IP: " IPSTR, IP2STR(&ip_info.ip));
            /* 关闭省电模式，保证吞吐率 */
            esp_wifi_set_ps(WIFI_PS_NONE);
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
        elapsed_ms += 100;
    }

    ESP_LOGE(TAG, "WiFi connection timeout");
    return ESP_FAIL;
}

/*
 * 断开 WiFi 并停止驱动。
 */
void net_disconnect(void)
{
    if (!s_net_inited) {
        return;   /* 从未连接过，无需断开 */
    }

    esp_wifi_disconnect();
    esp_wifi_stop();
    ESP_LOGI(TAG, "WiFi disconnected and stopped");
}
