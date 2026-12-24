#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#include "driver/gpio.h"
#include "driver/spi_common.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Hardware pin mapping for Waveshare ESP32-S3-LCD-1.47B (Schematic V1.2)
 * MCU: ESP32-S3R8 (16MB QIO Flash, 8MB Octal PSRAM)
 * Reserved internal PSRAM/Flash pins: GPIO26..GPIO37 (do not use)
 * Strapping pins: GPIO0 (BOOT), GPIO3, GPIO45 (LCD_DIN), GPIO46 (LCD_BL)
 */

/* Onboard ST7789V3 1.47-inch 172x320 SPI LCD */
#define BOARD_LCD_SPI_HOST          SPI2_HOST
#define BOARD_LCD_PIN_MOSI          GPIO_NUM_45
#define BOARD_LCD_PIN_SCLK          GPIO_NUM_40
#define BOARD_LCD_PIN_CS            GPIO_NUM_42
#define BOARD_LCD_PIN_DC            GPIO_NUM_41
#define BOARD_LCD_PIN_RST           GPIO_NUM_39
#define BOARD_LCD_PIN_BL            GPIO_NUM_46 /* Active HIGH via Q4 N-MOSFET */
#define BOARD_LCD_PIXEL_CLK_HZ      (40 * 1000 * 1000)

/* Landscape logical resolution (rotated from native 172x320 ST7789 panel) */
#define BOARD_LCD_H_RES             320
#define BOARD_LCD_V_RES             172
#define BOARD_LCD_GAP_X             0
#define BOARD_LCD_GAP_Y             34

/* External IR transceiver on header U2 (configurable via Kconfig) */
#define BOARD_IR_TX_GPIO            ((gpio_num_t)CONFIG_AC_IR_TX_GPIO)
#define BOARD_IR_RX_GPIO            ((gpio_num_t)CONFIG_AC_IR_RX_GPIO)

/* Onboard user button (Key2 / BOOT, 10k pull-up, active LOW) */
#define BOARD_BOOT_BTN_GPIO         GPIO_NUM_0

/* Reserved onboard peripherals (Phase 2 / Phase 3 - do not repurpose) */
#define BOARD_RGB_LED_GPIO          GPIO_NUM_38 /* WS2812B-0807 */

#define BOARD_IMU_I2C_SCL_GPIO      GPIO_NUM_47 /* QMI8658A SCL (10k pull-up) */
#define BOARD_IMU_I2C_SDA_GPIO      GPIO_NUM_48 /* QMI8658A SDA (10k pull-up) */
#define BOARD_IMU_INT1_GPIO         GPIO_NUM_13 /* QMI8658A INT1 */
#define BOARD_IMU_INT2_GPIO         GPIO_NUM_12 /* QMI8658A INT2 */
#define BOARD_IMU_I2C_ADDR          0x6B        /* SDO/SA0 tied to GND */

#define BOARD_SD_CLK_GPIO           GPIO_NUM_14 /* MicroSD 4-bit SDMMC */
#define BOARD_SD_CMD_GPIO           GPIO_NUM_15
#define BOARD_SD_D0_GPIO            GPIO_NUM_16
#define BOARD_SD_D1_GPIO            GPIO_NUM_18
#define BOARD_SD_D2_GPIO            GPIO_NUM_17
#define BOARD_SD_D3_GPIO            GPIO_NUM_21

#define BOARD_BAT_ADC_GPIO          GPIO_NUM_1  /* 200k/100k divider (Vbat / 3) */

#ifdef __cplusplus
}
#endif

#endif /* BOARD_CONFIG_H */
