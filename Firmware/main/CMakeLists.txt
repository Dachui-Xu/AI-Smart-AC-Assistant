idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES board_config config_store ac_protocol state_manager
                  ir_driver ac_manager wifi_manager mqtt_service
                  ui_manager cli_console device_hw esp_pm esp_system
)
