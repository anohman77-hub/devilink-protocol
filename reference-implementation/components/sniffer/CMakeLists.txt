# Learns an existing network by listening. Plain C.
idf_component_register(
    SRCS "sniffer.c"
    INCLUDE_DIRS "include"
    REQUIRES devilink zwave
)
