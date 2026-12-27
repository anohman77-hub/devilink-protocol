# The controller: acts as the CC of an existing network. ctl_rules.c is
# plain C.
idf_component_register(
    SRCS "controller.c" "ctl_rules.c"
    INCLUDE_DIRS "include"
    REQUIRES devilink radio zwave
    PRIV_REQUIRES esp_timer log
)
