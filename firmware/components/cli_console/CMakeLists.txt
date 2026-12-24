idf_component_register(
    SRCS "cli_console.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES console ac_protocol ac_manager config_store ir_driver
                  wifi_manager mqtt_service state_manager ui_manager
                  esp_system esp_timer heap freertos
)
