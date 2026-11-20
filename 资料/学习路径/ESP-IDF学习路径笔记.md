# ESP-IDF 学习路径笔记 · 便携式免接触毫米波手势触发器 G1

> 环境：ESP-IDF **v5.4.4**（`D:\v5.4.4\esp-idf`）
> 主控：ESP32-C6-N16（HP 核 160MHz + LP 核 20MHz，Wi-Fi 6 含 TWT，BLE 5，16MB Flash）
> 雷达：HLK-LD2410S（24GHz 存在感应，UART 输出状态/距离）
> 依据：《软件架构设计 v0.2》+《项目计划书 v0.2》

---

## 0. 阅读方法

- 每个例程的**入口文件**通常是 `main/` 目录下的 `*.c`（一个主文件）或 `main/` 里的 `CMakeLists.txt` 定义的组件。
- 先看例程 `README.md` 里的「How to use」和「Hardware Required」，再对照 `sdkconfig.defaults` 看省电/功能开关。
- 编译烧录统一用：`idf.py set-target esp32c6` → `idf.py build` → `idf.py flash monitor`。
- 本笔记所有路径均为**本地绝对路径**，可直接复制。

---

## 1. 第一优先级：决定项目成败的三个硬骨头

### 1.1 LP 核常读雷达 + HP 核按需唤醒（架构核心）

这是「LP 常开、HP 少醒」的实现基础，**优先级最高**。

| 例程 | 本地路径 | 对应你项目的知识点 |
|------|---------|------------------|
| LP 核 UART 收发（**重点**） | `D:\v5.4.4\esp-idf\examples\system\ulp\lp_core\lp_uart\lp_uart_echo\` | LP 核读 LD2410S 串口帧（状态/距离），是「LP 常读雷达」的直接模板 |
| LP 核 GPIO 唤醒 | `D:\v5.4.4\esp-idf\examples\system\ulp\lp_core\gpio_wakeup\` | LD2410S 命中距离门 → 唤醒 HP 核的握手机制 |
| LP 核中断 | `D:\v5.4.4\esp-idf\examples\system\ulp\lp_core\interrupt\` | LP 核中断处理，与 UART 事件配合 |
| 跨核临界区 | `D:\v5.4.4\esp-idf\examples\system\ulp\lp_core\inter_cpu_critical_section\` | LP/HP 共享内存的同步与互斥 |
| LP 核 ADC | `D:\v5.4.4\esp-idf\examples\system\ulp\lp_core\lp_adc\` | 电池电量在 LP 核低功耗采集（备选） |
| LP 核调试 | `D:\v5.4.4\esp-idf\examples\system\ulp\lp_core\debugging\` | LP 核程序的调试方法 |

**学习要点**：
- LP 核代码用 C 写，编译进独立的 `.bin`，由 HP 核运行时加载（`ulp_lp_core_load_binary`）。
- 重点理解 `lp_uart_echo` 里 LP 核如何初始化 UART、如何把数据交给 HP 核（通过共享内存 + 唤醒通知）。
- LD2410S 波特率 115200，LP 核 UART 驱动需确认支持该波特率。

### 1.2 Wi-Fi 6 TWT 低功耗保活（「常连但不常醒」）

你的 0.37mA 门槛全靠 TWT 参数化 + 省电模式。

| 例程 | 本地路径 | 对应你项目的知识点 |
|------|---------|------------------|
| 个体目标唤醒时间 iTWT（**重点**） | `D:\v5.4.4\esp-idf\examples\wifi\itwt\` | TWT 参数化；`sdkconfig.defaults.esp32c6` 是 C6 专属省电配置，直接决定保活功耗 |
| Wi-Fi 省电模式 | `D:\v5.4.4\esp-idf\examples\wifi\power_save\` | Modem-sleep / Light-sleep 切换，与 TWT 协同 |

**学习要点**：
- `itwt` 例程入口 `main\itwt_main.c`，注意 `sdkconfig.defaults.esp32c6` 里 `CONFIG_PM_*` 和 `CONFIG_ESP_WIFI_*` 的配置项。
- 你的目标是把「TWT 保活周期 60s + DTIM10 beacon」这套参数跑通并实测电流，这是 P0 功耗验证的核心。

### 1.3 MQTT/TLS 私有链路（事件上报 + 设备影子）

| 例程 | 本地路径 | 对应你项目的知识点 |
|------|---------|------------------|
| MQTT over TLS（**重点**） | `D:\v5.4.4\esp-idf\examples\protocols\mqtt\ssl\` | 事件上报、retained 消息（设备影子）、断连重连/重试退避 |
| MQTT 双向 TLS | `D:\v5.4.4\esp-idf\examples\protocols\mqtt\ssl_mutual_auth\` | 双向证书认证（如需） |

**学习要点**：
- `ssl` 例程演示了 TLS 证书配置 + `esp_mqtt_client` 的完整连接生命周期（connected / disconnected / data 事件回调）。
- 你的设备影子是「retained 消息 + QoS1」，重点看 `esp_mqtt_client_publish` 的 `retain` 与 `qos` 参数。
- 重连退避策略（`reconnect` 事件里的 backoff）对应你架构里的「MQTT/TLS 重连退避」。

---

## 2. 第二优先级：支撑完整链路

| 项目需求 | 例程 | 本地路径 | 对应知识点 |
|---------|------|---------|-----------|
| UART 读 LD2410S | uart_events | `D:\v5.4.4\esp-idf\examples\peripherals\uart\uart_events\` | HP 核侧事件驱动 UART，含环形缓冲（LD2410S 上报频率可配） |
| A/B 双分区 OTA | advanced_https_ota | `D:\v5.4.4\esp-idf\examples\system\ota\advanced_https_ota\` | 分区切换、回滚、anti-rollback 分区表 |
| Secure Boot v2 + Flash 加密 | efuse + flash_encryption | `D:\v5.4.4\esp-idf\examples\system\efuse\`、`D:\v5.4.4\esp-idf\examples\security\flash_encryption\` | `efuse` 例程含 `sdkconfig.ci.virt_sb_v2_and_fe.esp32c6` 与 `virt_secure_boot_v2.esp32c6`（C6 专属） |
| BLE 配网 | bleprph_wifi_coex + wifi_prov_mgr | `D:\v5.4.4\esp-idf\examples\bluetooth\nimble\bleprph_wifi_coex\`、`D:\v5.4.4\esp-idf\examples\provisioning\wifi_prov_mgr\` | BLE + WiFi 共存；配网引导流程 |
| 局域网 UDP 直控 | udp_server / udp_client | `D:\v5.4.4\esp-idf\examples\protocols\sockets\udp_server\`、`D:\v5.4.4\esp-idf\examples\protocols\sockets\udp_client\` | 断网兜底直控 |
| 电量 ADC 测量 | oneshot_read | `D:\v5.4.4\esp-idf\examples\peripherals\adc\oneshot_read\` | 电池 ADC 分压测量（HP 核侧） |

---

## 3. 第三优先级：工程化细节

| 项目需求 | 例程 | 本地路径 |
|---------|------|---------|
| 事件分发 | default_event_loop | `D:\v5.4.4\esp-idf\examples\system\esp_event\default_event_loop\` |
| NVS 存配置/阈值 | nvs_rw_value | `D:\v5.4.4\esp-idf\examples\storage\nvs_rw_value\` |
| 双核 IPC | ipc | `D:\v5.4.4\esp-idf\examples\system\ipc\` |
| FreeRTOS 任务 | freertos | `D:\v5.4.4\esp-idf\examples\system\freertos\` |
| 环形缓冲 | esp_ringbuf（组件） | 无独立 example，在 `uart_events` 与 `lp_uart` 例程中体现用法 |

> 注：崩溃诊断（coredump）在 v5.4.4 无独立 example，通过 `espcoredump` 组件 + `idf.py monitor` 后按 Ctrl+] 触发打印；崩溃现场回传依赖 `espcoredump` 组件，可在 `D:\v5.4.4\esp-idf\components\espcoredump\` 查看接口。

---

## 4. 分阶段动手路线（结合你的实际进度）

### 阶段 A：现在就能做（不等雷达，纯 C6 主控）

1. `itwt` + `power_save`：验证 TWT 保活 + 省电模式，实测 sleep 电流，判断能否逼近 0.37mA 门槛。
2. `light_sleep`（`D:\v5.4.4\esp-idf\examples\system\light_sleep\`）：熟悉 LP 核唤醒源与 Light-sleep 调度。
3. `lp_uart_echo`：先在 LP 核跑通 UART 自发自收，理解 LP 核程序加载机制。

### 阶段 B：LD2410S 到货后

1. `lp_uart_echo` + `uart_events`：先 HP 核读 LD2410S 串口，解析状态/距离帧，确认协议。
2. `gpio_wakeup` + `lp_uart`：迁移到 LP 核常读，命中距离门 → 唤醒 HP 核，跑通完整「LP 常读 + HP 少醒」链路。

### 阶段 C：完整链路

1. `mqtt/ssl`：事件上报 + 设备影子（retained 消息）。
2. `advanced_https_ota`：A/B 分区 OTA 全链路。
3. `efuse` + `flash_encryption`：Secure Boot v2 + Flash 加密（参考 C6 专属 sdkconfig）。
4. `wifi_prov_mgr`：BLE 配网。

---

## 5. 速查对照表（项目需求 → 组件 → 例程）

| 项目需求 | 组件 | 例程（相对 `D:\v5.4.4\esp-idf\examples\`） |
|---------|------|------------------------------------------|
| LP 核读雷达 | ulp | `system\ulp\lp_core\lp_uart\lp_uart_echo` |
| 距离门唤醒 HP | ulp | `system\ulp\lp_core\gpio_wakeup` |
| TWT 保活 | esp_wifi | `wifi\itwt` |
| 省电模式 | esp_pm / esp_wifi | `wifi\power_save` |
| 事件上报/影子 | mqtt / esp-tls | `protocols\mqtt\ssl` |
| OTA 双分区 | esp_https_ota | `system\ota\advanced_https_ota` |
| 安全启动 | esp_security / efuse | `system\efuse`、`security\flash_encryption` |
| BLE 配网 | bt / provisioning | `bluetooth\nimble\bleprph_wifi_coex`、`provisioning\wifi_prov_mgr` |
| UDP 直控 | lwip | `protocols\sockets\udp_server` |
| 电量 ADC | esp_adc | `peripherals\adc\oneshot_read` |
| UART 事件驱动 | esp_driver_uart | `peripherals\uart\uart_events` |
| NVS 阈值存储 | nvs_flash | `storage\nvs_rw_value` |

---

*本笔记由项目架构需求映射生成，路径均为 ESP-IDF v5.4.4 本地实测存在的官方例程。*
