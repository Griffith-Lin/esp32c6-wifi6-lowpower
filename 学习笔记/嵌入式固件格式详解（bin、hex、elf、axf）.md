# 嵌入式固件格式详解：bin、hex、elf、axf

> 背景：做 ESP32-C6 固件构建、烧录与 OTA 时，`build/` 目录里会同时出现 `.elf`、`.bin`、`.map` 等产物，Keil 工程里则是 `.axf`/`.hex`/`.bin`。搞清它们的关系，才能理解「烧录器到底把什么写进了 Flash」「OTA 升级包为什么是 bin」「死机地址怎么反查」。
>
> 一句话总纲：**`.elf`/`.axf` 是完整容器，`.bin`/`.hex` 是从容器里抽出来的可烧写字节；`.bin` 只有字节，`.hex` 是带地址与校验的文本封装。**

---

## 一、四个概念的上下游关系

```
C 源码 / 汇编
   │  编译器 arm-none-eabi-gcc / armclang
   ▼
.o  (.o 是 ET_REL 类型的 ELF，尚未分配最终地址)
   │  链接器 ld / armlink（按链接脚本 / scatter 文件排布地址）
   ▼
.elf 或 .axf   ← 完整容器：段 + 地址 + 符号 + 调试信息
   │  objcopy -O binary / fromelf --bin       │  objcopy -O ihex / fromelf --i32
   ▼                                          ▼
.bin  (纯字节流，无地址无校验)             .hex  (ASCII 记录，带地址与校验)
   │                                          │
   └──────────────► 烧录器 / Bootloader / OTA ◄──────────────┘
```

- **`.elf`（GCC 工具链）与 `.axf`（Keil Arm 工具链）是同一层的东西**，角色等价，都基于 ELF 格式。
- **`.bin` 和 `.hex` 是派生产物**，只含可加载段的字节，不包含符号表、调试信息与段结构。
- 调试器（Keil、J-Link、OpenOCD、esptool 烧 elf 场景较少）通常可直接吃 `.elf`/`.axf`，由它自己按程序头取段。

---

## 二、bin 与 hex 逐项对比

| 维度 | `.bin` | `.hex`（Intel HEX） |
|------|--------|---------------------|
| 本质 | 纯二进制字节流，与写入内存的内容一一对应 | ASCII 文本，每行一条记录 |
| 地址信息 | **不含**，起始地址由烧录工具或手册约定 | **内含**，每条数据记录带 16 位地址，配合扩展地址记录可覆盖 32 位空间 |
| 校验 | 无 | 每条记录自带 1 字节校验和 |
| 分段 / 空洞 | 无法表达。文件从最低地址连续铺到最高地址，中间空隙必须用 `0x00` 或 `0xFF` 填满 | 可表达。地址跳跃即代表空洞，不占文件体积 |
| 文件体积 | 1×（等于实际字节数） | 约 2.3–2.8×（每字节编码成 2 个 ASCII 字符，再加行头、校验与换行） |
| 可读性 | 需十六进制查看器 | 文本编辑器可直接打开 |
| 出错后果 | 起始地址填错就会烧到错误位置，可能覆盖 Bootloader 导致变砖 | 工具按记录地址写入，偏移错误的概率显著降低 |
| 典型用途 | OTA 升级包、Bootloader 加载、产线合并镜像、追求最小传输量 | 调试器下载、ISP/串口烧录、多段固件精确烧写 |
| 文件头 / 尾 | 无任何标记 | `:00000001FF` 为结束记录；`02`/`04` 为扩展地址记录 |
| 同族格式 | 无 | Motorola S-record（`.s19`/`.srec`），结构类似，用 `S0/S1/S3/S7` 记录 |

---

## 三、Intel HEX 记录格式

### 3.1 单行结构：`:LLAAAATT[DD...]CC`

| 字段 | 含义 |
|------|------|
| `:` | 行起始符 |
| `LL` | 数据字节数（1 字节，十六进制） |
| `AAAA` | 16 位偏移地址 |
| `TT` | 记录类型（见下表） |
| `DD...` | 数据字节，共 `LL` 个 |
| `CC` | 校验和 = 前面所有字节之和取补码，`CC = (0x100 − Sum) & 0xFF` |

### 3.2 记录类型

| TT | 名称 | 说明 |
|----|------|------|
| `00` | Data | 数据记录，写到 `基址 + AAAA` |
| `01` | End Of File | 文件结束，固定为 `:00000001FF` |
| `02` | Extended Segment Address | 扩展段地址，基址 = 值 × 16，用于 >64KB 寻址 |
| `03` | Start Segment Address | 起始执行地址（CS:IP，x86 类） |
| `04` | Extended Linear Address | 扩展线性地址，基址 = 值 << 16，ARM/RISC-V 最常用 |
| `05` | Start Linear Address | 起始执行地址（32 位，如复位向量），Cortex-M 一般可省略 |

### 3.3 实例解析（一份 STM32 固件的开头）

```
:020000040800F2
:0400000000200020BC
:00000001FF
```

- **` :020000040800F2 `**：`LL=02`、`AAAA=0000`、`TT=04`、数据 `0800`，表示基址 = `0x0800 << 16 = 0x08000000`。
  校验：`02+00+00+04+08+00 = 0x0E` → `0x100 − 0x0E = 0xF2` ✔
- **` :0400000000200020BC `**：`LL=04`、`AAAA=0000`、`TT=00`，数据 4 字节 `00 20 00 20`，写入地址 `0x0800_0000`（即初始 MSP = `0x20002000`，Cortex-M 向量表首项）。
  校验：`04+00+00+00+00+20+00+20 = 0x44` → `0x100 − 0x44 = 0xBC` ✔
- **` :00000001FF `**：结束记录，`LL=00`、`TT=01`，校验 `0x100 − 0x01 = 0xFF`。

> 超过 64KB 时：每条 `04` 记录设定高 16 位基址，后续 `00` 数据记录的 `AAAA` 在基址上做 16 位偏移，地址超过 `0xFFFF` 会自动回绕，需要新的 `04` 记录。

---

## 四、elf 与 axf：完整可执行容器

### 4.1 两者对照

| 项 | `.elf` | `.axf` |
|----|--------|--------|
| 全称 | Executable and Linkable Format | Arm eXecutable Format |
| 来源 | Unix System V ABI 定义，GCC / Clang 工具链普遍采用（`arm-none-eabi-gcc`） | Arm 官方工具链产物：Keil MDK 的 `armlink`、Arm Compiler 5/6 |
| 格式本质 | ELF 标准格式 | 基于 ELF 格式，附加 Arm 私有节与属性，`readelf`/`objdump` 同样能识别 |
| 常见扩展名 | `.elf`、`.out`（TI CCS）、`.abs` | `.axf` |
| 角色 | 链接器输出的完整可执行映像，直接供调试器、`objcopy` 使用 | 与 `.elf` 等价，供 Keil uVision / Arm DS 调试与 `fromelf` 转换 |

可以这样记：**ELF 是格式名，AXF 是 Arm 给同类嵌入式 ELF 产物起的名字**。Arm Compiler 6 的 `armclang`/`armlink` 输出同样是 ELF 容器，只是沿用 `.axf` 扩展名。

### 4.2 容器里装了什么

```
app.elf / app.axf
├── ELF 头 + 程序头       架构、入口地址、各加载段的 LMA/VMA
├── 可加载段（会进烧写映像）
│   ├── .isr_vector       中断向量表（Cortex-M）
│   ├── .text             指令
│   ├── .rodata           常量 / 字符串
│   └── .data             已初始化变量的初值（LMA 在 Flash，VMA 在 RAM）
├── 不进入烧写映像的部分
│   ├── .bss              未初始化变量：只记地址与大小，不占文件字节
│   ├── .symtab / .strtab 函数名、全局变量名及地址
│   └── .debug_*          DWARF 调试信息：源码行号、局部变量、类型
└── Arm 私有属性          .ARM.attributes、build attributes（AXF 另有 uVision 调试用节）
```

两个关键地址概念：

- **LMA（Load Address，加载地址）**：烧进 Flash 的位置。`.bin`/`.hex` 的地址就来自 LMA。
- **VMA（Virtual Address，运行地址）**：运行时所在地址。`.data` 的 LMA 在 Flash、VMA 在 RAM，由启动代码搬到 RAM；`.bss` 只有 VMA。

> 这也是 `.elf` 往往比 `.bin` 大好几倍的原因：文件头、段间对齐填充、符号表、DWARF 调试信息都不进 Flash。

### 4.3 为什么不能直接烧 elf

ELF 自带文件头、段表、对齐空隙与调试信息，这些不是目标芯片内存中的字节，必须由工具「抽取并铺平」为 `.bin`/`.hex`。调试器烧 elf 时也是先解析程序头，再按 LMA 写各段，效果等同。

---

## 五、转换工具与命令

| 目标 | GCC（`arm-none-eabi-*`） | Keil（`fromelf`） |
|------|--------------------------|-------------------|
| 生成 bin | `objcopy -O binary app.elf app.bin` | `fromelf --bin --output=app.bin app.axf` |
| 生成 hex | `objcopy -O ihex app.elf app.hex` | `fromelf --i32 --output=app.hex app.axf` |
| bin 转 hex（需给基址） | `objcopy -I binary -O ihex --change-addresses 0x08000000 app.bin app.hex` | 用 `srec_cat app.bin -binary -offset 0x08000000 -o app.hex -intel` |
| 反汇编 | `arm-none-eabi-objdump -d app.elf` | `fromelf -c app.axf` |
| 符号表 | `arm-none-eabi-nm app.elf` | `fromelf -s app.axf` |
| 段大小统计 | `arm-none-eabi-size app.elf` | `fromelf -z app.axf` |
| 查看段表 / 程序头 | `arm-none-eabi-readelf -l -S app.elf` | `fromelf -v app.axf` |

> Keil 中可在 Options for Target → User → After Build 填入 `fromelf --bin --output=@L.bin !L` 自动生成 bin。

---

## 六、在本项目（ESP-IDF / ESP32-C6）中的对应关系

`idf.py build` 之后的 `build/` 目录：

| 文件 | 是什么 | 烧录地址 |
|------|--------|----------|
| `xxx.elf` | 完整 ELF：含符号与 DWARF，调试与反查地址用 | 不直接烧（`idf.py flash` 会自己拆分） |
| `xxx.bin` | 应用固件，已过 `esptool image` 封装成 32 字节镜像头 + 段 + 校验 | 标准分区表下 `0x10000`（以分区表为准） |
| `bootloader/bootloader.bin` | 二级引导程序 | `0x0`（或 `0x1000`，视芯片与配置） |
| `partition-table.bin` | 分区表 | `0x8000` |
| `ota_data_initial.bin` | OTA 数据区初始内容 | 典型 `0xd000` |
| `xxx.map` | 链接器生成的地址布局图：每个函数/变量在哪、占多大 | 不烧，排障用 |
| `merged-binary.bin`（`idf.py merge-bin`） | 前面各 bin 按偏移合并成的整片镜像 | 整片烧到 `0x0` |

- ESP-IDF 的 OTA 升级包（`esp_https_ota` / `esp_ota_write` 接收的数据）是**应用 `.bin`**，不是 `.hex`。bin 内没有校验和字段，`esp_ota_end()` 只做镜像头校验，完整性与签名要靠 Secure Boot、镜像签名或自定义 CRC/版本头（见《OTA升级学习路径》）。
- 但注意：ESP-IDF 的 `xxx.bin` 并不是「裸 memset 镜像」，它已经是 `esptool` 封装过的应用镜像（头 32 字节，含 magic、段数、校验和、SHA256），这与裸机 MCU 用 objcopy 直接产出的裸 `.bin` 不同。
- 查死机的 PC 地址：在 `xxx.elf` 上用 `arm-none-eabi-addr2line -e build/xxx.elf 0x4200xxxx` 反查文件与行号，`xtensa-esp32c6-elf-addr2line` 或 `riscv32-esp-elf-addr2line` 按工具链前缀。

---

## 七、选型建议与常见坑

1. **OTA / Bootloader 加载优先 `.bin`**：体积最小、Bootloader 解析简单，按固定偏移（如 `0x10000`）顺序写 Flash；代价是必须自己附加 CRC32、版本号和长度做完整性校验。
2. **调试器烧写、产线烧录优先 `.hex`（或直接烧 elf）**：地址随文件携带，多段合并成一个 hex 一次烧完不会写错位置。
3. **`.bin` 无法跳过空洞**：若多个不连续段（如 Bootloader + 参数区 + App）硬合成一个 bin，中间会被填充大段字节，既浪费空间，也可能在脚本没写对时覆盖不希望写的区域；此时用 hex，或分段成多个 bin 按偏移分别烧。
4. **`.hex` 的校验和只防传输/格式错误，不防篡改**，也不能替代签名。安全升级的完整性必须靠 ECDSA/RSA 签名或至少 CRC32 + 版本检查。
5. **`.bin` 的大小 ≠ RAM 占用**：`.bss` 不占文件字节，`.data` 初值占 Flash 又在 RAM 中占空间（启动时复制），算资源要看 `.map` 或 `size` 的 text/data/bss 三项。
6. **反查符号必须拿到对应版本的 `.elf`**：构建脚本若把转换拆到别处，容易「bin 是新的、elf 是旧的」；把 objcopy/fromelf 挂在链接之后自动执行，并与版本号一起归档。
7. **`elf`/`axf` 不要丢**：`.bin`/`.hex` 丢了 elf 后再也无法反汇编、看符号、做 addr2line；产线可以只发 bin，但研发侧必须归档 elf + map（并保留编译时的 commit 号）。

---

## 八、易混淆点速查

| 说法 | 正确理解 |
|------|----------|
| 「bin 和 hex 内容不一样」 | 数据完全相同，hex 是同一份数据的文本封装（多地址、校验、分行） |
| 「hex 比 bin 大说明固件更大」 | hex 是 ASCII 编码，每字节 2 字符再加行头，文件大不代表占用 Flash 大 |
| 「bin 烧进去就行，不会出错」 | bin 不带地址，烧错基址会覆盖别的区；也不带校验，传输损坏无法发现 |
| 「axf 是 Arm 专有格式，和 elf 没关系」 | axf 基于 ELF 格式加 Arm 扩展，readelf/objdump 都能认 |
| 「elf 太大不能烧」 | 调试器按程序头只烧可加载段；大出来的是调试信息，不是 Flash 里的内容 |
| 「.bss 在 bin 里占一段 0」 | .bss 根本不占文件字节，只在段表里记地址与大小 |
| 「.data 初值在 RAM 里」 | 初值 LMA 在 Flash，由启动代码（`Reset_Handler` 里的 `.data` 搬运循环）复制到 VMA 所在的 RAM |

---

## 九、参考资料

- Intel HEX 格式规范（`:LLAAAATT[DD...]CC` 记录定义）
- ARM ELF ABI 规范（Arm 私有节与属性）
- GNU `objcopy` / `readelf` / `addr2line` 手册
- Arm `fromelf` User Guide（Keil MDK 文档）
- ESP-IDF 文档：构建系统（`idf.py build`、`idf.py merge-bin`）、镜像格式（`esptool image`）、分区表
