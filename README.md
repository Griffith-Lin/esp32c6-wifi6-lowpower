# ESP32-C6 低功耗手势交互终端

基于 **ESP32-C6 + ESP-IDF + FreeRTOS** 的低功耗手势交互终端。

核心链路：**LD1040 人体检测雷达经 EXT1 上升沿把芯片从 Deep-Sleep 唤醒 → 连 WiFi → Rd-03E 手势雷达（UART）识别手势 → 无人持续 10 秒自动入睡、用完断网**；支持**云端 OTA**（阿里云 OSS 清单 + HTTP Range 分片下载 + AES-128-CTR 解密 + CRC32 校验 + A/B 双分区）。

---

## 1. 架构（ESP-IDF 组件隔离）

主入口做薄入口（只做组装），业务下沉到各层，头文件只暴露接口、实现依赖收敛在 `.c` 里：

```
main/
├── main.c        # 薄入口：初始化驱动、创建 OTA 任务、进入 app_run()
└── app.c         # 应用层状态机：唤醒源、唤醒流程、10 秒无人入睡、断网、休眠
components/
├── ld_1040/      # 驱动层：人体检测雷达（GPIO3 电平 = 有没有人）
├── rd_03E/       # 驱动层：手势雷达（UART 中断驱动环形缓冲 + 帧解析状态机）
├── net/          # 网络层：WiFi 连/断统一收敛（含 NVS 初始化）
└── ota/          # 升级层：云端清单 + 分片下载 + AES-128 + CRC32 + A/B 切换 + 按键状态机
```

```mermaid
graph LR
    subgraph main["main（入口 + 应用层）"]
        M["main.c<br/>薄入口：初始化/建任务"] --> A["app.c<br/>低功耗唤醒主循环"]
    end
    subgraph comps["components（组件隔离，依赖单向）"]
        LD["ld_1040<br/>人体检测雷达（GPIO）"]
        RD["rd_03E<br/>手势雷达（UART 环形缓冲+状态机）"]
        NET["net<br/>WiFi 连接/断开"]
        OTA["ota<br/>云端分片 OTA"]
    end
    A --> LD
    A --> RD
    A --> NET
    OTA --> NET
    M --> OTA
```

---

## 2. 低功耗唤醒主循环（`main/app.c`）

```mermaid
flowchart TD
    S["Deep-Sleep"] -->|"LD1040 检测到人 → GPIO3 上升沿（EXT1）"| W["唤醒 = 复位重启 app_main"]
    W --> I["初始化驱动：挂起 ld_1040 / rd_03e 接收通路"]
    I --> C["唤醒即连 WiFi：net_connect()"]
    C --> L["持续轮询手势雷达：有人就解析手势并触发动作"]
    L --> D{"GPIO3 是否回落（人离开）"}
    D -->|"仍有人"| L
    D -->|"回落"| T["10 秒无人计时（中途有人则重新计时）"]
    T -->|"满 10 秒"| O["配置唤醒源：EXT1 GPIO3 any-high"]
    O --> X["用完即断网：net_disconnect()"]
    X --> Z["esp_deep_sleep_start()"]
    Z --> S
```

要点：

- **唤醒源**：`esp_sleep_enable_ext1_wakeup(1<<GPIO3, ESP_EXT1_WAKEUP_ANY_HIGH)`，LD1040 检测到人把 GPIO3 拉高即唤醒（Deep-Sleep 唤醒等价于复位，会重新走 `app_main`）。
- **唤醒即连网**：`app_run()` 一开始就 `net_connect()`；失败仅打印告警，**不阻断低功耗主线**。
- **无人 10 秒自动入睡**：GPIO3 回落时刻起计时 10 秒（`RADAR_IDLE_SLEEP_US`），中途又检测到人则重新计时。
- **用完即断网**：`net_disconnect()` 停掉 WiFi 驱动后再进 Deep-Sleep。
- sdkconfig 打开 `CONFIG_BOOTLOADER_SKIP_VALIDATE_IN_DEEP_SLEEP`（Deep-Sleep 唤醒跳过 bootloader 校验，减少唤醒时间/功耗）。

---

## 3. 手势雷达接收通路（`components/rd_03E`）

**UART 中断驱动的环形缓冲区 + 帧解析状态机**，适配低功耗场景下 256000 波特率雷达的稳定通信：

```
UART1 硬件 FIFO
  │ RX 中断（UART 驱动 ISR：把数据搬进驱动内部缓冲并向事件队列投 UART_DATA）
  ▼
UART 事件队列 ──► rd03e_rx_task（事件唤醒的搬运任务，非忙等）
  │ ring_push()
  ▼
环形缓冲区（512 字节，单生产者/单消费者，满则丢新字节并计数）
  │ ring_pop() 逐字节
  ▼
帧解析状态机：AA → 距离低 → 距离高 → 手势 → 55 校验
  │
  ▼
rd_03e_get_target()（应用层非阻塞调用，返回一帧硬件事实）
```

兼容的异常情况：

| 情况 | 处理 |
|---|---|
| **粘包**（一次读出多帧） | 状态机一次只解析一帧并返回，剩余字节留在环形缓冲区，下次调用接着消费 |
| **断帧**（一帧分几次到达） | 状态机进度（状态/距离/手势）用 static 变量跨调用保留 |
| **帧尾校验异常** | 帧尾不是 `0x55`：丢弃本帧、计数 `tail_err`，并重新对齐帧头（若该字节本身是 `0xAA` 则直接当新帧头） |
| **断帧超时** | 状态机停在半帧、超过 20ms 没有新字节：判为断帧，复位状态机（避免被一帧坏数据卡死） |
| **缓冲区溢出** | 环形缓冲区满时丢弃新字节并计 `overflow`，不覆盖未读数据 |
| **驱动层溢出** | `UART_FIFO_OVF` / `UART_BUFFER_FULL` 事件：清空输入缓冲与事件队列后继续收 |

`rd_03e_get_stats()` 可读取接收统计（`rx_bytes / frames_ok / noise_bytes / tail_err / timeout_err / overflow / dropped_events`）用于现场排查。

帧格式：`AA + 距离低 + 距离高（小端，cm） + 手势（0x00 无 / 0x01 有） + 55`，固定 5 字节。

---

## 4. 云端 OTA（`components/ota`）

### 4.1 分区表（A/B 双分区）

`partitions.csv`：

```csv
nvs,      data, nvs,     ,        0x4000,
otadata,  data, ota,     ,        0x2000,
factory,  app,  factory, ,        0x200000,
ota_0,    app,  ota_0,   ,        0x200000,
ota_1,    app,  ota_1,   ,        0x200000,
```

- `factory`：出厂分区，兜底；
- `ota_0 / ota_1`：A/B 两个升级分区交替写入（运行 `ota_0` 时下载到 `ota_1`，反之亦然，由 `esp_ota_get_next_update_partition()` 选空闲分区）；
- `otadata`：记录启动分区，bootloader 据此加载新固件；
- 每个 app 分区 2MB，Flash 16MB。

### 4.2 升级流程

```mermaid
flowchart TD
    K["IO9 按键长按（4 状态消抖状态机判定，3s）"] --> U["ota_check_and_upgrade()"]
    U --> N["net_connect() 连 WiFi"]
    N --> M["GET OTA 清单（阿里云 OSS 上的 manifest.json）"]
    M --> P["cJSON 解析清单：version/size/crc32/url/aes_key/aes_iv/chunk_size"]
    P --> S["esp_ota_get_next_update_partition() 选空闲分区"]
    S --> B["esp_ota_begin() 擦除目标分区"]
    B --> L{"按 chunk_size 循环：<br/>HTTP Range 分片下载（失败重试 3 次）"}
    L --> D["分片 AES-128-CTR 解密"]
    D --> C["累计整包 CRC32"]
    C --> W["esp_ota_write() 写入空闲分区"]
    W --> L
    L -->|"下完"| V{"整包 CRC32 与清单一致？"}
    V -->|"不一致"| F["esp_ota_abort() 丢弃 + 断网返回<br/>不影响低功耗主线"]
    V -->|"一致"| E["esp_ota_end() 校验镜像"]
    E --> SB["esp_ota_set_boot_partition() 切换启动分区"]
    SB --> R["esp_restart() 重启进入新固件"]
```

要点：

- **分片下载**：按 `chunk_size`（默认 4096，16 的倍数）用 `Range: bytes=offset-(offset+len-1)` 逐片请求；每片失败重试 3 次。阿里云 OSS 原生支持 Range。
- **AES-128-CTR 解密**：服务端用 `aes_key/aes_iv` 对明文固件做 AES-128-CTR 加密；设备端按分片偏移把计数器块推到 `offset/16` 处独立解密（CTR 是流模式，天然支持按偏移随机访问；CBC 做不到）。
- **CRC32 校验**：对解密后的明文累计 `esp_rom_crc32_le`，全部下完后与清单 `crc32` 比对；不一致即判失败。key/iv 不对也会在此暴露。
- **写入与切换**：`esp_ota_write()` 连续追加写入空闲分区 → `esp_ota_end()` 校验镜像 → `esp_ota_set_boot_partition()` 标记下次启动分区 → `esp_restart()`。
- **失败不影响主线**：`esp_ota_abort()` 丢弃半截镜像、`net_disconnect()` 断网后返回，`ota_task` 继续扫描按键，`app.c` 的休眠唤醒照常运行。
- **按键触发**：`ota_task` 用 **4 状态消抖状态机**（`IDLE → DEBOUNCE → PRESSED → RELEASE`，10ms 扫描，连续 3 次确认，长按 3 秒）在释放时判定长按/短按。

### 4.3 OTA 清单（`manifest.json`，部署在阿里云 OSS）

```json
{
  "version": "1.2.0",
  "size": 1048576,
  "crc32": "1a2b3c4d",
  "url": "https://<bucket>.oss-cn-<region>.aliyuncs.com/ota/esp32c6/app.bin.aes",
  "aes_key": "00112233445566778899aabbccddeeff",
  "aes_iv": "000102030405060708090a0b0c0d0e0f",
  "chunk_size": 4096
}
```

| 字段 | 含义 |
|---|---|
| `version` | 版本号（仅记录/展示） |
| `size` | 明文固件字节数 |
| `crc32` | 明文固件 CRC32（8 位十六进制） |
| `url` | 密文固件下载地址（阿里云 OSS） |
| `aes_key` | AES-128 密钥（32 位十六进制） |
| `aes_iv` | CTR 初始计数器块（32 位十六进制） |
| `chunk_size` | 分片大小（可选，默认 4096，需为 16 的倍数） |

> 本地联调：`OTA_MANIFEST_URL` 改成本机 HTTP 服务器地址即可（见 `OTA服务器端开启说明.md`）。

---

## 5. 低功耗排查结论（实测）

- **Deep-Sleep 电流 4.3mA → 9.6μA**：显式 `esp_deep_sleep_start()` 后仍 4.3mA，逐项做功耗归因（拆 CH343P → 4.32mA；拆 AMS1117 → 186.7μA；拆 RGB LED → **9.6μA**），根因是板载 LDO 反向漏电（约 4.1mA）与智能 RGB LED 静态电流（约 176μA）。详见 [学习笔记/ESP32-C6低功耗实测排查全记录.md](学习笔记/ESP32-C6低功耗实测排查全记录.md)。
- **WiFi 启动峰值电流触发欠压复位**：启动瞬间峰值 637mA 触发 BOD 复位；加 470μF + 0.1μF 储能电容后峰值降至 431mA，复位消除。
- **NVS 初始化收敛到网络层**：`nvs_flash_init()` 放在 `net_connect()` 首次调用里（`esp_wifi_init()` 之前），规避初始化顺序导致的崩溃；`esp_netif / esp_event / esp_wifi` 这些「只能初始化一次」的全局资源全部收敛在 `net` 组件内部。

---

## 6. 目录结构

```
esp32c6-wifi6-lowpower/
├── CMakeLists.txt
├── partitions.csv              # A/B 分区表（factory + ota_0 + ota_1）
├── sdkconfig  sdkconfig.defaults
├── main/
│   ├── main.c                  # 薄入口
│   ├── app.c / app.h           # 应用层状态机（唤醒/连网/10s 入睡/断网）
│   └── CMakeLists.txt
├── components/
│   ├── ld_1040/                # 人体检测雷达驱动（GPIO3）
│   ├── rd_03E/                 # 手势雷达驱动（UART 中断驱动环形缓冲 + 帧解析状态机）
│   ├── net/                    # 网络层（WiFi 连接/断开 + NVS 初始化）
│   └── ota/                    # 升级层（云端清单 + 分片下载 + AES-128 + CRC32 + A/B）
├── 学习笔记/                   # 低功耗排查、分层建议、OTA 学习路径等
├── 资料/                       # 雷达规格书等
└── OTA服务器端开启说明.md      # 本地联调 / 清单部署说明
```

---

## 7. 构建与烧录

环境：ESP-IDF v5.4.4（`IDF_PATH=D:\v5.4.4\esp-idf`）。

```bash
idf.py build
idf.py -p COMx flash monitor
```

- 目标：esp32c6；Flash 16MB；分区表用自定义 `partitions.csv`。
- 触发 OTA：长按 IO9 按键 3 秒（内部上拉，按下拉低）。
