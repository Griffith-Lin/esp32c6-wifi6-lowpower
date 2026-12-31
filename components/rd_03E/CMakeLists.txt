# rd_03E 组件构建脚本：声明编译源文件、对外头文件路径、依赖的组件
idf_component_register(
    SRCS "rd_03E.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_uart esp_timer
)
