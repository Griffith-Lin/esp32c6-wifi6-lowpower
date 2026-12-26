# net 组件构建脚本：声明编译源文件、对外头文件路径、依赖的组件
idf_component_register(
    SRCS "net.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_wifi esp_netif nvs_flash
)
