# ota 组件构建脚本：声明编译源文件、对外头文件路径、依赖的组件
idf_component_register(
    SRCS "ota.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_https_ota esp_http_client esp_partition net driver esp_timer
)
