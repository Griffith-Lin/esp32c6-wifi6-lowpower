# Rd-03E 固件烧录步骤

> 参考：CSDN《【Rd-03E】使用CH340给Rd03_E雷达模块烧录固件》
> 原文：https://blog.csdn.net/weixin_63135906/article/details/139539124
> 适用场景：Rd-03E 出厂固件为**手势识别**，本文记录如何烧录**精准测距**固件。烧录有两条路径：**烧录器（Keil5 + DAP/J-Link）** 和 **串口烧录（CH340 + ISP）**。

## 一、背景

Rd-03E 是安信可基于矽典微 S3KM111L 芯片的 24GHz 毫米波雷达模组，板载 MCU 为 **GD32E230K8**。

- 出厂固件：手势识别
- 可选固件：精准测距
- 固件下载地址：https://docs.ai-thinker.com/rd-03

## 二、路径一：烧录器烧录（Keil5 + DAP / J-Link）

官方在《Rd-03E 快速入门》文档中给出的标准方式，通过 **CMSIS-DAP** 或 **J-Link** 烧录器走 SWD 接口烧录。

### 准备工作

1. **烧录器**：CMSIS-DAP 或 J-Link（V9 以上）
2. **Keil5**（需安装 GD32E23x 器件支持包：`GiqaDevice.GD32E23x_DFP` 和 `ARM.CMSIS` pack）
3. **Rd-03E 固件文件**（hex）

### 接线

通过 J3 烧录口（SWD）连接：

| 引脚 | 名称 | 功能 |
|---|---|---|
| J3 Pin1 | GND | 接地 |
| J3 Pin2 | DIO | 数据口（SWDIO） |
| J3 Pin3 | CLK | 时钟信号（SWCLK） |
| J3 Pin4 | 3V3 | 电源输入 3.3V |

### Keil5 烧录步骤与注意事项

> ⚠️ 用 Keil5 烧录时，务必注意以下四个关键点：

1. **芯片要选对**：在 Device 中正确选择 **GD32E230K8**（对应 GD32E23x 系列，Flash 64KB）。
2. **勾选全盘擦除**：`Options for Target` → `Debug` → `Settings` → `Flash Download`，在 Download Function 中勾选 **Erase Full Chip**（全盘擦除），避免旧参数区残留导致异常（如 `sn: 0xffffffff`、`Error: dataLen is too long`）。
3. **烧录即复位**：在 Download Function 中勾选 **Reset and Run**，烧录完成后自动复位运行。
4. **Name of Executable 写 hex 文件全称**：在 `Output` 页的 **Name of Executable** 中，填入要烧录的 **hex 文件完整文件名**（含 `.hex` 扩展名），确保 Load 到正确的固件。

### 烧录流程

1. 按 SWD 接线连接烧录器与 Rd-03E。
2. 在 Keil5 中配置好上述四点。
3. 点击 **Download**（或 F8）烧录。
4. 观察 Build Output，确认出现 `Erase Done.`、`Programming Done.`、`Verify OK.`。

## 三、路径二：串口烧录（CH340 + ISP）

对于没有 CMSIS-DAP / J-Link 烧录器的情况，可用 **CH340 + GD 官方串口烧录软件（GigaDevice MCU ISP Programmer）** 通过串口 ISP 烧录。

### 准备工作

1. **CH340 USB 转串口模块** × 1
2. **GigaDevice MCU ISP Programmer**（GD 官方串口烧录软件）
   - 下载地址（新版，推荐）：https://www.gd32mcu.com/cn/download/7?kw=GD32E2
   - 备选（CSDN）：https://download.csdn.net/download/praguejing/19600339
   - 注意：2.x 版本可能无法烧录（没有 GD32E230 型号选项），需使用支持 GD32E2 系列的版本。
3. **Rd-03E 固件文件**（hex）

### 接线

Rd-03E 没有引出 BOOT0 引脚，需要在**上电时拉高 BOOT 引脚**，方法是用镊子或公对公杜邦线把 **3V3 与 BOOT 引脚短接一下**，确保上电瞬间 BOOT 为高电平，进入 ISP 下载模式。

- 串口接线：CH340 的 TX/RX 与 Rd-03E 的 RX/TX 交叉连接，共地。

### 烧录操作步骤

1. **进入 ISP 模式**：上电时短接 3V3 与 BOOT 引脚，使 BOOT 拉高。
2. **打开软件**：解压并双击 `GigaDevice MCU ISP Programmer` 的 exe。
3. **选择串口**：选择 CH340 对应的正确串口号，点击「下一步」。若芯片成功进入下载模式则能顺利进入下一页；若提示错误，回到第 1 步重复。
4. **选择芯片型号**：选择 **GD32E230K8**，点击「下一步」。
5. **选择固件**：选择要烧录的 hex 固件路径，点击「下一步」。
6. **一路下一步**：只要第一步成功进入烧录界面，后续一路下一步即可完成烧录。

## 四、验证

烧录完成后，打开串口软件验证：

- **波特率设置为 256000**（注意：不是 115200，此处易踩坑）。
- 操作顺序：刷新 → 连接设备 → 开始。

实测：本模块（精准测距固件）测距范围约 **30 ~ 714 cm**。

## 五、注意事项 / 踩坑记录

| 事项 | 说明 |
|---|---|
| 波特率 | 必须为 **256000**，不是 115200 |
| 芯片型号 | Keil5 与 ISP 软件均需选对 **GD32E230K8** |
| 擦除方式 | Keil5 烧录务必勾选 **Erase Full Chip**（全盘擦除） |
| 烧录后复位 | Keil5 勾选 **Reset and Run**，或烧完手动重新上电 |
| Executable 名称 | Keil5 的 Name of Executable 需写 hex 文件全称 |
| BOOT 引脚 | 串口 ISP 需上电时拉高（短接 3V3 与 BOOT），否则进不了 ISP 模式 |
| 软件版本 | 串口 ISP 需使用支持 GD32E230 型号的 Programmer 版本，2.x 可能无此型号 |
| 烧录方式 | 两条路径：Keil + DAP/J-Link 走 SWD；CH340 走串口 ISP |

## 六、参考链接

- 安信可 Rd-03 文档中心：https://docs.ai-thinker.com/rd-03
- 测距指导手册（中文版）：https://docs.ai-thinker.com/_media/rd-03e%E7%B2%BE%E5%87%86%E6%B5%8B%E8%B7%9D%E7%94%A8%E6%88%B7%E6%89%8B%E5%86%8C%E4%B8%AD%E6%96%87%E7%89%88.pdf
- 安信可论坛《使用ch340给rd03_e雷达烧录固件》：https://bbs.ai-thinker.com/forum.php?mod=viewthread&tid=44286
