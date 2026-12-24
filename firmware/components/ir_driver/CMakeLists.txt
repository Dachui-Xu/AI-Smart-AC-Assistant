idf_component_register(
    SRCS "ir_tx.c" "ir_rx.c"
    INCLUDE_DIRS "include"
    REQUIRES ac_protocol esp_driver_gpio
    PRIV_REQUIRES esp_driver_rmt board_config freertos
)
