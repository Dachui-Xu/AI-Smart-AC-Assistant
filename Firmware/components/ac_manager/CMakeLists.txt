idf_component_register(
    SRCS "ac_manager.c" "ac_cmd_validator.c"
    INCLUDE_DIRS "include"
    REQUIRES ac_protocol state_manager
    PRIV_REQUIRES ir_driver config_store mqtt_service board_config device_hw ui_manager esp_driver_gpio esp_hw_support esp_timer esp_system freertos
)
