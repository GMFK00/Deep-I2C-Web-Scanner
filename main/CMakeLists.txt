idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    PRIV_REQUIRES
        esp_driver_gpio
        esp_driver_i2c
        esp_event
        esp_http_server
        esp_netif
        esp_wifi
        nvs_flash
)
