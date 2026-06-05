idf_component_register(
    SRCS
        "ota_framework.c"
        "boot_manager.c"
        "state_store.c"
        "manifest_client.c"
        "downloader.c"
        "health_monitor.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES esp_netif
    PRIV_REQUIRES
        app_update
        esp_http_client
        esp_partition
        esp_system
        mbedtls
        json
        nvs_flash
)
