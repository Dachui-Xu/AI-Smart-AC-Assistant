idf_component_register(
    SRCS "state_manager.c"
    INCLUDE_DIRS "include"
    REQUIRES ac_protocol
    PRIV_REQUIRES freertos esp_system
)
