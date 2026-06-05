idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver esp_netif esp_event nvs_flash lwip esp_timer
                  esp_app_format ota_framework
    EMBED_TXTFILES "server_root_ca.pem"
)