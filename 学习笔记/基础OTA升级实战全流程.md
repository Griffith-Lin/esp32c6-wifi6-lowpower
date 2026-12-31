# 基础 OTA 升级实战全流程（ESP32-C6）

> 本文记录「本地 HTTP 服务器 + IO9 中断触发」最简 OTA 从零到跑通的完整过程，重点是踩坑与排查。
> 对应《OTA升级学习路径.md》的「第 1 步：最基础 OTA」，本文是它的落地版本。
> 最终跑通日期：2026-12-26。
>
> ⚠ 后续演进：代码里的 OTA 已从这里的 `esp_https_ota` 最简版升级为
> **「云端清单 + HTTP Range 分片下载 + AES-128-CTR 解密 + CRC32 校验 + A/B 切换」**，
> 按键触发也从中断改成了 4 状态消抖状态机轮询。当前实现见 `components/ota/ota.c`、
> 根目录 `README.md` 与 `OTA服务器端开启说明.md`；本文保留作为第 1 步的历史记录。

---

## 一、最终跑通的整体架构

```
按键（IO9，内部上拉，按下拉低）
        │ 下降沿中断
        ▼
  ota 任务（xTaskNotify 唤醒）
        │
        ├─ net_connect()      // 唤醒即连 WiFi
        ├─ esp_https_ota()    // 下载 → 校验 → 写入 ota_0 → 标记活动分区
        └─ 重启（esp_restart）
        ▼
  bootloader 从新分区启动（A/B 切换）
```

- **触发方式**：IO9 下降沿中断，在 ISR 中 `vTaskNotifyGiveFromISR()`，ota 任务里 `ulTaskNotifyTake()` 收通知后执行下载重活。
- **下载方式**：`esp_https_ota()`（封装好了下载+校验+写入+切换），配合 `CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP` 走明文 HTTP（仅测试用）。
- **网络管理**：统一收敛到 `net` 组件，ota 和 app 都调用 `net_connect()` / `net_disconnect()`，唤醒即连、用完即断。

---

## 二、分区表（A/B 双分区）

`partitions.csv`：

```csv
nvs,      data, nvs,     0x9000,  0x4000
otadata,  data, ota,     0xd000,  0x2000
factory,  app,  factory, 0x10000, 0x200000
ota_0,    app,  ota_0,   0x210000,0x200000
ota_1,    app,  ota_1,   0x410000,0x200000
```

- `factory`：出厂分区，兜底。
- `ota_0 / ota_1`：双分区交替写入。运行 factory 时下载到 ota_0，重启后切到 ota_0。
- `otadata`：记录当前活动分区，bootloader 据此决定从哪启动。
- 每个 app 分区 2MB（`0x200000`），Flash 需 16MB（`CONFIG_ESPTOOLPY_FLASHSIZE_16MB`）。

---

## 三、核心代码要点

### 1. OTA 触发（main.c 里 GPIO 中断）

```c
// IO9 内部上拉，按键按下拉低 → 下降沿中断
gpio_config_t io = {
    .pin_bit_mask = 1ULL << 9,
    .mode = GPIO_MODE_INPUT,
    .pull_up_en = GPIO_PULLUP_ENABLE,
    .intr_type = GPIO_INTR_NEGEDGE,
};
gpio_install_isr_service(0);
gpio_isr_handler_add(GPIO_NUM_9, ota_isr, NULL);

// ISR 中只置标志，重活交给任务
static void IRAM_ATTR ota_isr(void *arg) {
    ota_notify_from_isr();   // 内部 vTaskNotifyGiveFromISR
}
```

### 2. OTA 下载（ota.c）

```c
esp_http_client_config_t config = {
    .url = OTA_FIRMWARE_URL,
};
esp_https_ota_config_t ota_config = {
    .http_config = &config,
};
esp_err_t err = esp_https_ota(&ota_config);
if (err == ESP_OK) {
    ESP_LOGI(TAG, "OTA success, rebooting ...");
    esp_restart();
}
```

### 3. 关键 sdkconfig 开关

```ini
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP=y
```

> **注意**：`skip_cert_common_name_check` 是无效选项。允许明文 HTTP 的真正开关是
> `CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP`（`menuconfig` → Component config → ESP HTTPS OTA → Allow HTTP for OTA）。

---

## 四、电脑侧 HTTP 服务器

在**项目根目录**（不是 build 目录）运行：

```bash
cd G:\github\esp32c6-wifi6-lowpower
python -m http.server 8000
```

- 服务器根目录 = 项目根目录，所以固件的 URL 路径是 `build/sample_project.bin`。
- 验证：浏览器或 curl 访问 `http://<电脑IP>:8000/build/sample_project.bin`，返回 200 且大小约 1MB 即为正常。

---

## 五、踩坑全记录（按排查顺序）

### 坑 1：`esp_log` 组件名错误
`PRIV_REQUIRES` 里写 `esp_log` 报 unknown name，正确组件名是 **`log`**。

### 坑 2：固件溢出分区
编译出的固件 1061KB 超过了最初的 600KB 分区 → 分区扩到 2MB×3，Flash 改 16MB。

### 坑 3：Brownout 欠压复位
WiFi 启动瞬间峰值电流实测 637mA，触发 BOD 复位 → 加 470μF + 0.1μF 电容，峰值降至 400mA。

### 坑 4：`sta is connecting, return error`
`esp_wifi_connect()` 重复调用报错 → 只调一次，循环里只轮询 IP。

### 坑 5：NVS 未初始化崩溃
`ESP_ERR_NVS_NOT_INITIALIZED` → `esp_wifi_init()` 前必须先 `nvs_flash_init()`。收敛到 net 组件的 `net_connect()` 首次调用时完成。

### 坑 6：Checksum mismatch
改了代码只 `build` 没重新 `flash` → 重新烧录即可。

### 坑 7：5GHz 连不上
改用 2.4GHz（channel 6），成功拿到 IP。

### 坑 8：`No option for server verification is enabled`
`skip_cert_common_name_check` 无效，真正开关是 `CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP`。

### 坑 9（本次最大坑）：HTTP 连接超时 `select() timeout`
**现象**：WiFi 已连上、拿到 IP、URL 也对，但 `esp_https_ota` 始终 `ESP_ERR_HTTP_CONNECT`。

**根因（两个叠加）**：
1. **IP 填错**：最初 URL 里的 `192.168.31.116` 不是电脑的真实 IP。电脑真实 WiFi 网卡（WLAN）IP 要单独确认，`ipconfig` 里有多个虚拟网卡（VMware、WSL/Hyper-V）会干扰判断。
2. **Windows 公用网络防火墙**：每次电脑连接新网络（路由器、手机热点），Windows 都会把它识别为「公用网络」并**自动开启防火墙**，拦截 `python -m http.server` 的入站连接。表现为「本机能访问、外部设备连不上」。

**解决**：
- 确认电脑真实 IP：`ipconfig` 看「无线局域网适配器 WLAN」的 IPv4。
- 临时方案：关闭公用网络防火墙。
- 长期方案（推荐，不用一直关防火墙）：
  ```powershell
  netsh advfirewall firewall add rule name="OTA HTTP 8000" dir=in action=allow protocol=TCP localport=8000
  ```

**验证技巧**：用手机连同一 WiFi，浏览器访问 `http://<电脑IP>:8000/`，能打开 = 网络+服务器正常；打不开 = 防火墙或 AP 隔离。

### 坑 10：路由器 AP 隔离（备用排查项）
如果关了防火墙、服务器也对，但外部设备仍连不上，可能是路由器开了「客户端隔离/AP 隔离」，去路由器后台关闭。

---

## 六、成功标志（对照日志）

```
I ota: OTA triggered by IO9, starting upgrade ...
I net: WiFi connected, IP: 192.168.31.42
I ota: Downloading firmware from http://192.168.31.149:8000/build/sample_project.bin
I esp_https_ota: Starting OTA...
I esp_https_ota: Writing to <ota_0> partition at offset 0x210000
I esp_image: segment 0 ... (6 个 segment 全部加载)
I ota: OTA success, rebooting ...
--- 重启 ---
I boot: Loaded app from partition at offset 0x210000   ← 从 ota_0 启动，A/B 切换成功
```

重启后 bootloader 从 `ota_0`（`0x210000`）加载应用，说明 `otadata` 正确标记了新活动分区。

---

## 七、待优化（对应愿景后续）

1. **URL 不再写死**：从 NVS 读取下载地址 + 版本号，配合 MQTT 下发升级指令。
2. **固定电脑 IP**：路由器给电脑 MAC 绑定静态 IP，避免 IP 变化反复改代码。
3. **HTTPS + 签名**：正式环境切 HTTPS，加 Secure Boot v2 + Flash Encryption（对应学习路径第 4 步）。
4. **PENDING_VERIFY 回滚**：新固件启动后自检通过才 `esp_ota_mark_app_valid_cancel_rollback()`，失败自动回滚（第 3 步）。
