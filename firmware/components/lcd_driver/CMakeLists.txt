idf_component_register(
    SRCS "lcd_driver.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_lcd
    PRIV_REQUIRES board_config esp_driver_spi esp_driver_gpio esp_driver_ledc freertos
)
