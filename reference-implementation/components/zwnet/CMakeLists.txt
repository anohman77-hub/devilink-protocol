# Z-Wave network management of node 1: the lost-RS exchange, protocol command
# class 0x01. zwnet_frames.c is plain C.
idf_component_register(
    SRCS "zwnet.c" "zwnet_frames.c" "zwnet_routes.c"
    INCLUDE_DIRS "include"
    REQUIRES zwave
    PRIV_REQUIRES esp_timer log
)
