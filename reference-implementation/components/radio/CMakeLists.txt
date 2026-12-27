# The DEVIlink PHY on a CC1101. radio_chips.c is plain C.
idf_component_register(
    SRCS "radio.c" "radio_chips.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES cc1101 esp_driver_gpio esp_driver_rmt esp_driver_spi esp_timer
)
