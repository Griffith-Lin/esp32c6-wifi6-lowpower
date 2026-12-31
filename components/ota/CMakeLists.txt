# ota 组件构建脚本：声明编译源文件、对外头文件路径、依赖的组件
#   app_update  : esp_ota_begin/write/end/set_boot_partition（A/B 分区切换）
#   json        : cJSON，解析云端 OTA 清单
#   mbedtls     : AES-128-CTR 分片解密
idf_component_register(
    SRCS "ota.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES app_update esp_partition esp_http_client json mbedtls net driver esp_timer
)
