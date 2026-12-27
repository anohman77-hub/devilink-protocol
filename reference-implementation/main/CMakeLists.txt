idf_component_register(
    SRCS "app_main.c" "sniff_app.c" "console.c"
    PRIV_REQUIRES console controller devilink esp_driver_spi esp_timer log radio sniffer store
                  zwave zwnet
)
