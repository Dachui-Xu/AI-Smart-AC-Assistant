/**
 * @file lcd_driver.c
 * @brief ST7789V3 SPI2 DMA display controller and LEDC PWM backlight driver.
 *
 * Panel notes (LBS147TC-IF15 on Waveshare ESP32-S3-LCD-1.47B):
 *   - Native controller GRAM is 240x320, while visible glass is 172x320 centered
 *     horizontally ((240 - 172) / 2 = 34 px offset). When rotated to landscape
 *     (swap_xy=true in ui_manager), this offset becomes BOARD_LCD_GAP_Y = 34.
 *   - Normally-black IPS glass requires esp_lcd_panel_invert_color(true).
 *   - Backlight pin GPIO46 drives an external N-MOSFET (Q4), active-HIGH.
 */

#include "lcd_driver.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "board_config.h"

static const char *TAG = "lcd_driver";

#define LCD_BL_LEDC_MODE        LEDC_LOW_SPEED_MODE
#define LCD_BL_LEDC_TIMER       LEDC_TIMER_0
#define LCD_BL_LEDC_CHANNEL     LEDC_CHANNEL_0
#define LCD_BL_LEDC_FREQ_HZ     5000U       /* 5 kHz PWM avoids visible flicker and audible coil whine */
#define LCD_BL_LEDC_RES         LEDC_TIMER_8_BIT
#define LCD_BL_MAX_DUTY         255U

#define LCD_DMA_LINES           40U         /* Matches LVGL draw buffer stripe height in ui_manager.c */

static esp_lcd_panel_io_handle_t s_io_handle = NULL;
static esp_lcd_panel_handle_t s_panel_handle = NULL;
static uint8_t s_bl_percent = 0;
static bool s_bl_paused = false;
static bool s_panel_sleeping = false;

/* Configure LEDC PWM timer/channel for backlight dimming (initially OFF & paused). */
static esp_err_t backlight_init(void)
{
    ledc_timer_config_t timer_cfg = {
        .speed_mode = LCD_BL_LEDC_MODE,
        .duty_resolution = LCD_BL_LEDC_RES,
        .timer_num = LCD_BL_LEDC_TIMER,
        .freq_hz = LCD_BL_LEDC_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer_cfg), TAG, "ledc_timer_config failed");

    /* Backlight starts at 0% to hide power-on GRAM noise until initial UI frame renders. */
    ledc_channel_config_t ch_cfg = {
        .gpio_num = BOARD_LCD_PIN_BL,
        .speed_mode = LCD_BL_LEDC_MODE,
        .channel = LCD_BL_LEDC_CHANNEL,
        .timer_sel = LCD_BL_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch_cfg), TAG, "ledc_channel_config failed");
    (void)ledc_stop(LCD_BL_LEDC_MODE, LCD_BL_LEDC_CHANNEL, 0);
    (void)ledc_timer_pause(LCD_BL_LEDC_MODE, LCD_BL_LEDC_TIMER);
    s_bl_percent = 0;
    s_bl_paused = true;
    return ESP_OK;
}

esp_err_t lcd_driver_init(esp_lcd_panel_io_handle_t *out_io,
                          esp_lcd_panel_handle_t *out_panel)
{
    if (out_io == NULL || out_panel == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_panel_handle != NULL) {
        *out_io = s_io_handle;
        *out_panel = s_panel_handle;
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight_init failed");

    spi_bus_config_t bus_cfg = {
        .sclk_io_num = BOARD_LCD_PIN_SCLK,
        .mosi_io_num = BOARD_LCD_PIN_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = (int)(BOARD_LCD_H_RES * LCD_DMA_LINES * sizeof(uint16_t)),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BOARD_LCD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO),
                        TAG, "spi_bus_initialize failed");

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = BOARD_LCD_PIN_DC,
        .cs_gpio_num = BOARD_LCD_PIN_CS,
        .pclk_hz = BOARD_LCD_PIXEL_CLK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BOARD_LCD_SPI_HOST,
                                                 &io_cfg, &s_io_handle),
                        TAG, "esp_lcd_new_panel_io_spi failed");

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = BOARD_LCD_PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(s_io_handle, &panel_cfg, &s_panel_handle),
                        TAG, "esp_lcd_new_panel_st7789 failed");

    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel_handle), TAG, "panel reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel_handle), TAG, "panel init failed");

    /* LBS147TC-IF15 is a normally-black IPS panel; color inversion (0x21) is required. */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel_handle, true),
                        TAG, "panel invert_color failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel_handle, BOARD_LCD_GAP_X, BOARD_LCD_GAP_Y),
                        TAG, "panel set_gap failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel_handle, true),
                        TAG, "panel disp_on_off failed");
    s_panel_sleeping = false;

    *out_io = s_io_handle;
    *out_panel = s_panel_handle;
    ESP_LOGI(TAG, "ST7789V3 initialized (%dx%d landscape, gap=(%d,%d), PCLK=%u MHz)",
             BOARD_LCD_H_RES, BOARD_LCD_V_RES, BOARD_LCD_GAP_X, BOARD_LCD_GAP_Y,
             (unsigned)(BOARD_LCD_PIXEL_CLK_HZ / 1000000U));
    return ESP_OK;
}

esp_err_t lcd_driver_set_backlight(uint8_t percent)
{
    if (percent > 100U) {
        percent = 100U;
    }

    if (percent == 0U) {
        ESP_RETURN_ON_ERROR(ledc_stop(LCD_BL_LEDC_MODE, LCD_BL_LEDC_CHANNEL, 0),
                            TAG, "ledc_stop failed");
        if (!s_bl_paused) {
            ESP_RETURN_ON_ERROR(ledc_timer_pause(LCD_BL_LEDC_MODE, LCD_BL_LEDC_TIMER),
                                TAG, "ledc_timer_pause failed");
            s_bl_paused = true;
        }
        s_bl_percent = 0;
        return ESP_OK;
    }

    if (s_bl_paused) {
        ESP_RETURN_ON_ERROR(ledc_timer_resume(LCD_BL_LEDC_MODE, LCD_BL_LEDC_TIMER),
                            TAG, "ledc_timer_resume failed");
        s_bl_paused = false;
    }

    uint32_t duty = ((uint32_t)percent * LCD_BL_MAX_DUTY) / 100U;
    ESP_RETURN_ON_ERROR(ledc_set_duty(LCD_BL_LEDC_MODE, LCD_BL_LEDC_CHANNEL, duty),
                        TAG, "ledc_set_duty failed");
    ESP_RETURN_ON_ERROR(ledc_update_duty(LCD_BL_LEDC_MODE, LCD_BL_LEDC_CHANNEL),
                        TAG, "ledc_update_duty failed");
    s_bl_percent = percent;
    return ESP_OK;
}

uint8_t lcd_driver_get_backlight(void)
{
    return s_bl_percent;
}

esp_err_t lcd_driver_set_sleep(bool sleep)
{
    if (s_panel_handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sleep == s_panel_sleeping) {
        return ESP_OK;
    }

    if (sleep) {
        (void)lcd_driver_set_backlight(0);
        esp_err_t err = esp_lcd_panel_disp_on_off(s_panel_handle, false);
        if (err == ESP_OK) {
            err = esp_lcd_panel_disp_sleep(s_panel_handle, true);
        }
        if (err == ESP_OK) {
            s_panel_sleeping = true;
            ESP_LOGD(TAG, "ST7789V3 entered sleep mode (SLPIN)");
        } else {
            ESP_LOGW(TAG, "ST7789V3 sleep enter failed: %s", esp_err_to_name(err));
        }
        return err;
    }

    esp_err_t err = esp_lcd_panel_disp_sleep(s_panel_handle, false);
    if (err == ESP_OK) {
        /* ST7789V3 requires >= 5 ms after SLPOUT before DISPON; 20 ms gives clean margin. */
        vTaskDelay(pdMS_TO_TICKS(20));
        err = esp_lcd_panel_disp_on_off(s_panel_handle, true);
    }
    if (err == ESP_OK) {
        s_panel_sleeping = false;
        ESP_LOGD(TAG, "ST7789V3 exited sleep mode (SLPOUT)");
    } else {
        ESP_LOGW(TAG, "ST7789V3 sleep exit failed: %s", esp_err_to_name(err));
    }
    return err;
}
