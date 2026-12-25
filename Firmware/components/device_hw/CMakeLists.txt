idf_component_register(
    SRCS "device_hw.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES board_config esp_adc esp_driver_rmt esp_timer log
)
