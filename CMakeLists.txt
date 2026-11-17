# =============================================================================
# 工程根目录的 CMakeLists.txt（整个项目的主构建脚本）
#
# 这个文件只负责两件事：
#   1. 把 ESP-IDF 的构建系统"挂"进来（include 那一行）
#   2. 声明工程名（project 那一行），由 IDF 自动完成剩下的全部工作
#
# 下面这几行样板代码必须"按这个顺序"出现，CMake 才能正确工作。
# 顺序不能乱，也不要在这几行中间插入自己的语句。
# =============================================================================

# -----------------------------------------------------------------------------
# 1) 声明所需的最低 CMake 版本
#
# 低于 3.22 的 CMake 会直接报错退出。
# 【类比 STM32】相当于 CubeMX/Keil 工程里要求的工具链版本 —— 版本太低就打不开。
# 这一行的数字跟着 IDF 版本走：IDF v6.x 要求 3.22，早期的 v5.x 只要求 3.16。
# 所以看到这行，基本能判断本工程是用较新的 IDF 创建的。
# -----------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.22)

# -----------------------------------------------------------------------------
# 2) 引入 ESP-IDF 的构建逻辑（整个文件里最关键的一行）
#
# $ENV{IDF_PATH} 是系统环境变量，指向 IDF 的安装根目录，
#   例如 C:\Espressif\frameworks\esp-idf-v6.0.3
# 它由 export.bat / export.sh（或 IDE 的 "ESP-IDF Terminal"）设置。
# 如果这个变量没设置，这一步会直接失败 —— 这是新手最常见的第一道坎，
# 表现是报错找不到 .../tools/cmake/project.cmake。
#
# project.cmake 里做了哪些事？
#   - 重新定义了 project() 宏（所以它必须在 project() 之前 include，否则无效）
#   - 自动扫描 components/ 下的所有组件，逐个执行它们的 CMakeLists.txt
#   - 生成链接脚本、分区表、bootloader 与 app 镜像
#   - 注册 menuconfig / flash / monitor / size 等自定义构建目标
#
# 【类比 STM32】相当于 CubeMX 生成的 Makefile 里那一大坨东西：
#   startup_stm32xxx.s、.ld 链接脚本、HAL 库和 CMSIS 的 include 路径、
#   一长串 .c 源文件清单、openocd 烧写命令……
#   区别是 STM32 那边全部平铺在 Makefile 里要你自己维护，
#   而 IDF 把这一切封装进 project.cmake，你只要 include 一行就全都有了。
# -----------------------------------------------------------------------------
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# -----------------------------------------------------------------------------
# 3) 开启"精简构建"（MINIMAL_BUILD），只编译 main 组件及其依赖
#
# IDF 自带上百个组件（WiFi、蓝牙、USB、各种外设驱动……）。
# 如果全量编译，每次 clean build 要好几分钟，其中绝大部分根本用不到。
# 打开这个开关后，构建系统只把 main 以及 main 依赖的组件拉进构建流程。
#
# 【类比 STM32】就是 Keil 工程里"只把用到的 .c 加入 Source Group"，
#   而不是把整个 HAL 库目录一次性拖进去；
#   也等价于 CubeMX 里勾选 "Copy only the necessary library files"。
#
# 注意两点：
#   a. 它优化的是"编译哪些文件"，主要是省编译时间，
#      并不等于裁剪最终固件大小。真正的功能裁剪在 menuconfig 里做。
#   b. 副作用：如果代码里用到了某个组件，却没在 main/CMakeLists.txt 的
#      PRIV_REQUIRES / REQUIRES 里写出来，开启本开关后该组件不会被编译，
#      于是报 "undefined reference to xxx" 或找不到头文件。
#      本工程 main/CMakeLists.txt 里写了 PRIV_REQUIRES spi_flash esp_driver_gpio，
#      就是因为用了 gpio_* 和 esp_flash_* 这些 API 必须显式声明依赖。
#      排查这类报错时，最快的办法是先把这里临时改成 OFF 验证一下。
# -----------------------------------------------------------------------------
idf_build_set_property(MINIMAL_BUILD ON)

# -----------------------------------------------------------------------------
# 4) 定义工程名，必须放在最后一行
#
# 这一行才是真正"启动构建"的动作：内部会调用 idf_build_process()，
# 此时才会去扫描组件、读取 sdkconfig、生成各种配置头文件。
#
# 工程名决定了产物文件名：
#   build/hello_world.bin   （烧进 flash 的固件）
#   build/hello_world.elf   （带调试符号的可执行文件，给 GDB / 反汇编用）
#   build/hello_world.map   （内存分布图，看谁占了 flash/RAM）
#
# 【类比 STM32】相当于 Keil 的 Project name / CubeIDE 的工程名。
# 想改名就连同 build 目录一起清掉重建，别只改这里 ——
# 旧的产物会留在 build/ 里造成混淆。
#
# 另外：main 是 IDF 约定的默认入口组件（相当于 Keil 里的 main.c 所在的 group），
# 必须有 main/CMakeLists.txt 并用 idf_component_register() 注册源文件，
# 否则会提示找不到 app_main。
# -----------------------------------------------------------------------------
project(sample_project)
