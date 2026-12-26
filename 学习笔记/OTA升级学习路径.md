# OTA 升级学习路径（ESP32-C6）

> 面向最终目标：低功耗手势交互终端的远程 OTA 固件体系。
> 核心前提：ESP-IDF 官方已提供成熟的 OTA 机制（`esp_ota_ops` + `app_update` 组件），
> 愿景里的 Secure Boot、Flash Encryption、A/B 双分区、PENDING_VERIFY、断点续传、灰度、熔断，
> **绝大多数是官方原语的组合，而非从零重写**。正确姿势：先用官方例程跑通最简 OTA，再逐层叠加。

---

## 一、总体路径总览

```
第 1 步  最基础 OTA（本地 HTTP 服务器升级）
   ↓
第 2 步  理解分区表与双分区（A/B）
   ↓
第 3 步  回滚与 PENDING_VERIFY
   ↓
第 4 步  安全加固（Secure Boot v2 + Flash Encryption + 签名）
   ↓
第 5 步  工程化增强（断点续传、灰度、熔断）
```

每一步都能独立跑通、独立验证，再往上叠加。

---

## 二、分步详解

### 第 1 步：最基础 OTA —— 本地 HTTP 服务器升级

- **目标**：ESP32 从本机（PC）上的 HTTP 服务器下载新固件，校验、写入、重启生效。
- **官方例程**：`examples/system/ota/simple_ota_example`（HTTP 版）。
- **需掌握的概念**：
  - `esp_ota_begin() / esp_ota_write() / esp_ota_end()`
  - 分区表 `ota_0 / ota_1`
  - `esp_https_ota`（封装好的 HTTPS 版，后续直接换用）
- **意义**：理解 OTA 的最小闭环，**必须先跑通**。

### 第 2 步：理解分区表与双分区（A/B）

- **目标**：搞懂 `factory / ota_0 / ota_1` 的职责，以及「运行 ota_0 时下载到 ota_1，重启后切到 ota_1」的流程。
- **关键文件**：`partitions.csv` 的定制。
- **要点**：
  - `factory`：出厂分区，作为兜底。
  - `ota_0 / ota_1`：双分区交替写入，保证升级失败可回退。

### 第 3 步：回滚与 PENDING_VERIFY

- **目标**：新固件启动后，应用主动调用 `esp_ota_mark_app_valid_cancel_rollback()` 才算「验证通过」；否则重启若干次后自动回滚到旧版本。
- **官方例程**：`native_ota_example` 已内置 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`。
- **对应愿景**：`PENDING_VERIFY 自检通过才 mark valid`、`连续 3 次失败即回滚`。

### 第 4 步：安全加固（Secure Boot v2 + Flash Encryption + 签名）

- **目标**：镜像签名（ECDSA P-256）、加密存储、防篡改。
- **对应愿景**：Secure Boot v2 / Flash Encryption / ECDSA P-256。
- **注意**：必须建立在前面几步跑通之后，否则出问题时难以定位是 OTA 问题还是安全问题。

### 第 5 步：工程化增强（断点续传、灰度、熔断）

- **内容**：
  - 断点续传（HTTPS Range + 偏移续传）
  - 灰度下发（按设备分组 / 百分比 1%→100%）
  - 失败率熔断（失败率 >0.5% 停止下发）
- **性质**：这是 **服务端 + 设备端配合** 的业务逻辑，官方没有开箱即用，需自行在设备端写、服务端（或云平台）配合。
- **建议**：最后做，依赖前 4 步的稳定基础。

---

## 三、升级通道的三种形态

| 方案 | 说明 | 适用 |
|------|------|------|
| A. HTTPS 直连服务器下载 | 最常见，官方原生支持 | 推荐从这起步 |
| B. 云平台 OTA 服务 | AWS IoT OTA / 阿里云 / 腾讯云 IoT 固件升级，平台封装灰度/回滚 | 想省服务端工作量 |
| C. 完全自建 | 自己写服务端分发 + 设备端断点续传 | 需要完全掌控 |

---

## 四、当前行动项

1. 确认 ESP-IDF 版本（`idf.py --version`），决定例程路径与 API 名称。
2. 跑通第 1 步官方 `simple_ota_example`（或 `native_ota_example`），本地 HTTP 推新固件到 C6。
3. 依次推进第 2～5 步，每步跑通后再进入下一步。
