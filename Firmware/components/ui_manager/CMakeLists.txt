idf_component_register(
    SRCS "ui_manager.c"
    INCLUDE_DIRS "include"
    REQUIRES state_manager
    PRIV_REQUIRES lcd_driver board_config esp_lcd esp_timer freertos
)
