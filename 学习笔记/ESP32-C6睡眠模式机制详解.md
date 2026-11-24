# ESP32-C6 睡眠模式机制详解

> 背景：本项目做「低功耗 + LD1040 雷达人体检测」，核心就是让芯片在 deep sleep 和「被唤醒干活」之间切换。理解睡眠模式是低功耗设计的根基。
>
> 数据来源：ESP-IDF v5.4 官方文档 `system/sleep_modes`。本文聚焦 ESP32-C6（RISC-V 单核 + LP 协处理器）。

---

## 一、四种电源/工作模式总览

| 模式 | 主 CPU | RAM | WiFi/BT | 功耗量级 | 用途 |
|------|--------|-----|---------|---------|------|
| **Active** | 正常运行 | 全保持 | 可用 | 最高（几十 mA） | 正常工作 |
| **Modem sleep** | 运行 | 全保持 | 射频休眠（连接保持） | 中等 | 保连接的省电 |
| **Light sleep** | 时钟门控暂停 | 大部分保持 | 断电 | 低（百 µA 级） | 快速唤醒的省电 |
| **Deep sleep** | 完全断电 | 大部分断电 | 断电 | 最低（几 µA） | 极致低功耗 |

> 功耗具体数值以《ESP32-C6 技术规格书》为准，上表为量级参考。

---

## 二、核心区别：Light sleep vs Deep sleep

这是最关键的对照，决定了你的程序怎么写：

| 对比项 | Light sleep | Deep sleep |
|--------|-------------|------------|
| 主 CPU | 时钟门控（clock-gated），电压降低 | **断电** |
| 数字外设 | 时钟门控 | APB_CLK 驱动的外设全部断电 |
| RAM | 大部分保持 | 大部分断电，仅 RTC 高速内存保持 |
| RTC 控制器 | 保持供电 | 保持供电 |
| ULP 协处理器 | 保持（可选） | 保持（可选） |
| Flash | 默认不断电 | **强制断电** |
| **唤醒后** | **从睡眠处继续执行**，状态保留 | **芯片复位，重新跑 bootloader → app_main** |
| 进入 API | `esp_light_sleep_start()` | `esp_deep_sleep_start()` |
| 返回值 | 唤醒后返回 | 不返回（除非被拒绝） |

**一句话记住**：
- Light sleep = **「打个盹，醒来接着干」**——RAM 和状态都在，代码从原位置继续。
- Deep sleep = **「关机重启」**——醒来是全新启动，`app_main` 从头执行。

---

## 三、各模式可用的唤醒源

### Deep sleep 唤醒源（本项目用的是 EXT1）

| 唤醒源 | 说明 | 使能 API |
|--------|------|---------|
| 定时器 | RTC 定时器，微秒精度 | `esp_sleep_enable_timer_wakeup()` |
| 外部唤醒 EXT0 | 单路 RTC GPIO | `esp_sleep_enable_ext0_wakeup()` |
| 外部唤醒 EXT1 | 多路 RTC GPIO，任意高/任意低 | `esp_sleep_enable_ext1_wakeup()` |
| ULP 协处理器 | ULP 睡眠期间运行，事件时唤醒 | `esp_sleep_enable_ulp_wakeup()` |
| GPIO 唤醒 | 仅 RTC IO（独立 API） | `esp_deep_sleep_enable_gpio_wakeup()` |

### Light sleep 专属唤醒源（deep sleep 不可用）

| 唤醒源 | 说明 | 使能 API |
|--------|------|---------|
| GPIO 唤醒 | 支持 RTC IO 和数字 IO，逐引脚配置高低电平 | `esp_sleep_enable_gpio_wakeup()` |
| UART 唤醒 | RX 引脚检测上升沿 | `esp_sleep_enable_uart_wakeup()` |

### 关键差异点

- **GPIO 唤醒**（`esp_sleep_enable_gpio_wakeup`）和 **UART 唤醒**是 **Light sleep 专属**。
- **定时器、EXT0/EXT1、ULP** 两种模式都支持。
- ESP32-C6 的 RTC/低功耗唤醒 GPIO 为 **GPIO0 ~ GPIO7**（对应 LP IO），本项目用 GPIO3。

---

## 四、唤醒原因查询：esp_sleep_get_wakeup_cause()

Deep sleep 醒来是「重启」，程序只能靠这个函数「事后查证」是被什么叫醒的。返回枚举值：

| 枚举值 | 含义 |
|--------|------|
| `ESP_SLEEP_WAKEUP_UNDEFINED` | 复位并非由退出 deep sleep 引起（如冷启动） |
| `ESP_SLEEP_WAKEUP_EXT0` | 外部信号经 RTC_IO 触发 |
| `ESP_SLEEP_WAKEUP_EXT1` | 外部信号经 RTC_CNTL 触发 |
| `ESP_SLEEP_WAKEUP_TIMER` | 定时器触发 |
| `ESP_SLEEP_WAKEUP_ULP` | ULP 程序触发 |
| `ESP_SLEEP_WAKEUP_GPIO` | GPIO 触发（部分芯片仅 light sleep） |
| `ESP_SLEEP_WAKEUP_UART` | UART 触发（仅 light sleep） |
| `ESP_SLEEP_WAKEUP_WIFI` | WiFi 触发（仅 light sleep） |
| `ESP_SLEEP_WAKEUP_BT` | 蓝牙触发（仅 light sleep） |
| `ESP_SLEEP_WAKEUP_TOUCHPAD` | 触摸传感器触发 |
| `ESP_SLEEP_WAKEUP_COCPU` | 协处理器中断触发 |
| `ESP_SLEEP_WAKEUP_VAD` | 语音活动检测触发 |

> `ESP_SLEEP_WAKEUP_ALL` 不是唤醒原因，是用于 `esp_sleep_disable_wakeup_source()` 禁用所有唤醒源的参数。

---

## 五、本项目中的应用

LD1040 低功耗方案的本质：

1. 芯片 deep sleep（主 CPU 断电，功耗最低）；
2. **只有 GPIO3 的 EXT1 唤醒检测电路值守**（连 LP/RTC 子系统，由 VDDPST1 供电）；
3. LD1040 检测到人 → 拉高 GPIO3 → 唤醒电路触发 → 芯片复位重启 → 跑 `app_main` → `app_run` 判断「是雷达叫醒的」（`ESP_SLEEP_WAKEUP_EXT1`）→ 处理 → 再睡。

对应代码要点（见 `app.c`）：

```c
/* 配置 GPIO3 任意高电平唤醒 */
esp_sleep_enable_ext1_wakeup(1ULL << 3, ESP_EXT1_WAKEUP_ANY_HIGH);

/* 醒来后查证唤醒原因 */
switch (esp_sleep_get_wakeup_cause()) {
case ESP_SLEEP_WAKEUP_EXT1:   /* 雷达唤醒 */ break;
case ESP_SLEEP_WAKEUP_TIMER:  /* 心跳 */   break;
default:                      /* 冷启动 */ break;
}
```

---

## 六、易混淆点提醒

1. **Deep sleep 期间程序「不运行」**——不是「暂停等待」，而是「彻底停机」，唤醒=重启。
2. **Light sleep 才保留 RAM 和状态**，若需要「醒来接着跑」的场景，用 light sleep 而非 deep sleep。
3. **GPIO 唤醒有两套 API**：light sleep 用 `esp_sleep_enable_gpio_wakeup()`（支持数字 IO），deep sleep 用 `esp_deep_sleep_enable_gpio_wakeup()`（仅 RTC IO）。
4. **保持 WiFi/BT 连接**不能直接进 deep/light sleep，要用「Modem sleep + 自动 light sleep」组合模式。
5. **EXT1 是电平触发**：睡眠时若唤醒引脚已处于触发电平，会立即唤醒——雷达持续检测到人时，可能陷入「醒了又立即被叫醒」的循环，需在应用层处理「等待电平回落再睡」。
