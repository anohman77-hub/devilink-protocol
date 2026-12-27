# The DEVIlink codec. Plain C.
idf_component_register(
    SRCS "devilink.c"
    INCLUDE_DIRS "include"
    REQUIRES zwave
)
