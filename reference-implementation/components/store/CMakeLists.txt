# What the sniffer found and the user set, in flash (NVS).
idf_component_register(
    SRCS "store.c"
    INCLUDE_DIRS "include"
    REQUIRES controller devilink
    PRIV_REQUIRES esp_timer log nvs_flash
)
