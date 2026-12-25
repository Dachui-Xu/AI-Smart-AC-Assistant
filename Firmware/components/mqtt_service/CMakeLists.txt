idf_component_register(
    SRCS "mqtt_service.c" "mqtt_codec.c"
    INCLUDE_DIRS "include"
    REQUIRES ac_protocol state_manager
    PRIV_REQUIRES config_store board_config esp_event esp_timer esp_system esp_hw_support esp_wifi freertos mbedtls
)
