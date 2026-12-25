idf_component_register(
    SRCS "config_store.c"
    INCLUDE_DIRS "include"
    REQUIRES ac_protocol
    PRIV_REQUIRES nvs_flash esp_rom board_config
)
