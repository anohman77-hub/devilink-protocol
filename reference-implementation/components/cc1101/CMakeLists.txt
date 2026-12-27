# The CC1101 chip: registers, strobes, FIFOs. Knows nothing about Z-Wave.
idf_component_register(
    SRCS "cc1101.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_spi esp_driver_gpio
    PRIV_REQUIRES esp_timer
)
