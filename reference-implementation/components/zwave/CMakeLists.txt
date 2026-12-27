# Z-Wave MAC and network layer of node 1. zw_frame.c is plain C.
idf_component_register(
    SRCS "zw_frame.c" "zw_mac.c" "zw_nwk.c" "zw_route.c"
    INCLUDE_DIRS "include"
    REQUIRES radio
    PRIV_REQUIRES esp_hw_support esp_rom esp_timer log nvs_flash
)
