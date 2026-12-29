/**
 * @file device_hw.c
 * @brief Battery voltage ADC monitor (GPIO1), WS2812B status LED (GPIO38), and USB PM lock.
 *
 * Battery sensing:
 *   - Waveshare ESP32-S3-LCD-1.47B uses a 200k / 100k resistive divider on GPIO1
 *     (ADC1_CH0), scaling Vbat by 1/3.
 *   - Averages 8 oneshot samples with curve-fitting calibration (falls back to
 *     linear scaling if eFuse calibration is unavailable).
 *   - Flags low_battery when a connected battery (Vbat >= 2800 mV) stays at or
 *     below CONFIG_AC_LOW_BATTERY_MV (default 3500 mV) for 2 consecutive samples;
 *     clears at threshold + 100 mV.
 *
 * Status LED (WS2812B-0807 on GPIO38):
 *   - Uses ESP-IDF v6 esp_driver_rmt bytes encoder at 10 MHz (1 tick = 100 ns).
 *   - Enables RMT only for the ~35 us pixel transfer and immediately disables it
 *     so the driver releases its internal PM lock between updates.
 *   - Driven by an on-demand one-shot esp_timer (0 Hz when idle).
 *   - Supports RGB (Waveshare WS2812B-0807) and GRB byte orders via Kconfig.
 *   - Blue double-blink on IR TX takes priority over low-battery red blinking.
 *
 * USB Serial/JTAG PM guard:
 *   - Holds ESP_PM_NO_LIGHT_SLEEP while a USB host is connected (with 2-sample
 *     disconnect debounce) so console/host-app sessions stay stable, and releases
 *     the lock automatically when running on battery power.
 */

#include "device_hw.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#if CONFIG_PM_ENABLE && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "esp_pm.h"
#endif

#include "board_config.h"

static const char *TAG = "device_hw";

/* Battery divider on schematic V1.2: (200k + 100k) / 100k = 3 */
#define BAT_ADC_UNIT            ADC_UNIT_1
#define BAT_ADC_CHANNEL         ADC_CHANNEL_0   /* GPIO1 on ESP32-S3 */
#define BAT_ADC_ATTEN           ADC_ATTEN_DB_12
#define BAT_DIVIDER_RATIO       3U
#define BAT_SAMPLE_COUNT        8U
#define BAT_CONNECTED_MIN_MV    2800U           /* Below 2.8 V treated as no battery / USB-only */
#define BAT_LOW_HYSTERESIS_MV   100U            /* Exit low-bat at threshold + 100 mV to prevent flicker */
#define BAT_LOW_CONFIRM_SAMPLES 2U              /* Require consecutive low readings before warning */
#define BAT_REPORT_DELTA_MV     20U             /* Suppress tiny noise changes in UI updates */

/* WS2812B timing at 10 MHz RMT clock (1 tick = 100 ns) */
#define WS2812_RES_HZ           10000000U
#define WS2812_BLUE_LEVEL       50U
#define WS2812_RED_LEVEL        40U

/* On-demand LED blink intervals (timer stays stopped when idle -> 0 Hz wakeups) */
#define LED_IR_BLINK_STEP_MS    100U
#define LED_LOW_BAT_ON_MS       200U
#define LED_LOW_BAT_OFF_MS      1800U           /* 2.0 s cycle with only 2 wakeups instead of 20 */

#define USB_DISCONNECT_CONFIRM  2U              /* Avoid dropping COM port on brief SOF jitter */

static adc_oneshot_unit_handle_t s_adc_handle = NULL;
static adc_cali_handle_t s_adc_cali = NULL;
static bool s_adc_cali_enabled = false;

static rmt_channel_handle_t s_led_chan = NULL;
static rmt_encoder_handle_t s_led_encoder = NULL;
static StaticSemaphore_t s_led_mutex_buf;
static SemaphoreHandle_t s_led_mutex = NULL;

static esp_timer_handle_t s_bat_timer = NULL;
static esp_timer_handle_t s_led_timer = NULL;

static device_hw_bat_cb_t s_bat_cb = NULL;
static void *s_bat_cb_ctx = NULL;
static uint32_t s_last_reported_mv = 0;
static bool s_last_reported_low = false;
static uint8_t s_low_confirm_cnt = 0;
static bool s_low_battery = false;

/* LED state protected by s_led_mutex */
static uint8_t s_ir_blink_steps = 0;
static bool s_low_bat_phase_on = false;
static bool s_led_is_on = false;

#if CONFIG_PM_ENABLE && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
static StaticSemaphore_t s_usb_pm_mutex_buf;
static SemaphoreHandle_t s_usb_pm_mutex = NULL;
static esp_pm_lock_handle_t s_usb_pm_lock = NULL;
static bool s_usb_pm_held = false;
static uint8_t s_usb_disc_cnt = 0;
#endif

static void led_schedule_next_locked(uint32_t delay_ms)
{
    if (s_led_timer == NULL) {
        return;
    }
    (void)esp_timer_stop(s_led_timer);
    (void)esp_timer_start_once(s_led_timer, (uint64_t)delay_ms * 1000ULL);
}

static esp_err_t ws2812_write_rgb_locked(uint8_t r, uint8_t g, uint8_t b)
{
    if (s_led_chan == NULL || s_led_encoder == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

#if CONFIG_AC_RGB_LED_ORDER_RGB
    /* Waveshare ESP32-S3-LCD-1.47B WS2812B-0807 uses RGB byte order */
    uint8_t pixel[3] = { r, g, b };
#else
    /* Classic WS2812B uses GRB byte order */
    uint8_t pixel[3] = { g, r, b };
#endif

    rmt_transmit_config_t tx_cfg = {
        .loop_count = 0,
        .flags = {
            .eot_level = 0,
            .queue_nonblocking = false,
        },
    };

    /*
     * Enable RMT only for the ~35 us transfer so the driver's internal PM lock
     * is immediately released afterwards and does not block Automatic Light Sleep.
     */
    esp_err_t err = rmt_enable(s_led_chan);
    if (err != ESP_OK) {
        return err;
    }

    err = rmt_transmit(s_led_chan, s_led_encoder, pixel, sizeof(pixel), &tx_cfg);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(s_led_chan, pdMS_TO_TICKS(50));
    }

    esp_err_t dis_err = rmt_disable(s_led_chan);
    return (err != ESP_OK) ? err : dis_err;
}

static void led_timer_cb(void *arg)
{
    (void)arg;
    if (s_led_mutex == NULL) {
        return;
    }

    if (xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) {
        /* Retry shortly so we never strand the LED turned on. */
        if (s_led_timer != NULL) {
            (void)esp_timer_start_once(s_led_timer, 50000ULL);
        }
        return;
    }

    /* Priority 1: blue double-blink during IR transmission (ON-OFF-ON-OFF) */
    if (s_ir_blink_steps > 0) {
        bool on = (s_ir_blink_steps % 2U) == 0U;
        ws2812_write_rgb_locked(0, 0, on ? WS2812_BLUE_LEVEL : 0);
        s_led_is_on = on;
        s_ir_blink_steps--;
        s_low_bat_phase_on = false;

        if (s_ir_blink_steps > 0) {
            led_schedule_next_locked(LED_IR_BLINK_STEP_MS);
        } else if (s_low_battery) {
            led_schedule_next_locked(LED_LOW_BAT_OFF_MS);
        }
        xSemaphoreGive(s_led_mutex);
        return;
    }

    /* Priority 2: periodic red flash when battery is low (200 ms ON / 1800 ms OFF) */
    if (s_low_battery) {
        if (!s_low_bat_phase_on) {
            ws2812_write_rgb_locked(WS2812_RED_LEVEL, 0, 0);
            s_led_is_on = true;
            s_low_bat_phase_on = true;
            led_schedule_next_locked(LED_LOW_BAT_ON_MS);
        } else {
            ws2812_write_rgb_locked(0, 0, 0);
            s_led_is_on = false;
            s_low_bat_phase_on = false;
            led_schedule_next_locked(LED_LOW_BAT_OFF_MS);
        }
    } else {
        if (s_led_is_on) {
            ws2812_write_rgb_locked(0, 0, 0);
            s_led_is_on = false;
        }
        s_low_bat_phase_on = false;
        /* Stay stopped when idle (0 Hz wakeups). */
    }

    xSemaphoreGive(s_led_mutex);
}

static esp_err_t init_battery_adc(void)
{
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = BAT_ADC_UNIT,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit_cfg, &s_adc_handle),
                        TAG, "adc_oneshot_new_unit failed");

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    esp_err_t err = adc_oneshot_config_channel(s_adc_handle, BAT_ADC_CHANNEL, &chan_cfg);
    if (err != ESP_OK) {
        adc_oneshot_del_unit(s_adc_handle);
        s_adc_handle = NULL;
        return err;
    }

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = BAT_ADC_UNIT,
        .chan = BAT_ADC_CHANNEL,
        .atten = BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_adc_cali) == ESP_OK) {
        s_adc_cali_enabled = true;
    } else {
        ESP_LOGW(TAG, "ADC curve-fitting calibration unavailable; using linear approximation");
    }
#endif

    ESP_LOGI(TAG, "Battery ADC initialized on GPIO%d (ratio=%u, low=%umV, interval=%us, cali=%s)",
             (int)BOARD_BAT_ADC_GPIO, (unsigned)BAT_DIVIDER_RATIO,
             (unsigned)CONFIG_AC_LOW_BATTERY_MV, (unsigned)CONFIG_AC_BAT_SAMPLE_INTERVAL_SEC,
             s_adc_cali_enabled ? "curve-fit" : "linear");
    return ESP_OK;
}

static esp_err_t init_status_led(void)
{
    s_led_mutex = xSemaphoreCreateMutexStatic(&s_led_mutex_buf);
    if (s_led_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    rmt_tx_channel_config_t tx_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .gpio_num = BOARD_RGB_LED_GPIO,
        .mem_block_symbols = 64,
        .resolution_hz = WS2812_RES_HZ,
        .trans_queue_depth = 2,
        .flags = {
            .invert_out = false,
            .with_dma = false,
        },
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&tx_cfg, &s_led_chan),
                        TAG, "WS2812 rmt_new_tx_channel failed");

    rmt_bytes_encoder_config_t bytes_cfg = {
        .bit0 = {
            .level0 = 1,
            .duration0 = 4, /* 400 ns */
            .level1 = 0,
            .duration1 = 9, /* 900 ns */
        },
        .bit1 = {
            .level0 = 1,
            .duration0 = 8, /* 800 ns */
            .level1 = 0,
            .duration1 = 5, /* 500 ns */
        },
        .flags = {
            .msb_first = 1,
        },
    };
    esp_err_t err = rmt_new_bytes_encoder(&bytes_cfg, &s_led_encoder);
    if (err != ESP_OK) {
        rmt_del_channel(s_led_chan);
        s_led_chan = NULL;
        return err;
    }

    /* Ensure LED starts off and RMT channel returns to disabled state. */
    xSemaphoreTake(s_led_mutex, portMAX_DELAY);
    err = ws2812_write_rgb_locked(0, 0, 0);
    s_led_is_on = false;
    xSemaphoreGive(s_led_mutex);
    if (err != ESP_OK) {
        rmt_del_encoder(s_led_encoder);
        rmt_del_channel(s_led_chan);
        s_led_encoder = NULL;
        s_led_chan = NULL;
        return err;
    }

    esp_timer_create_args_t led_timer_args = {
        .callback = led_timer_cb,
        .name = "status_led",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&led_timer_args, &s_led_timer),
                        TAG, "status_led timer create failed");

    ESP_LOGI(TAG, "WS2812B status LED initialized on GPIO%d (order=%s, on-demand timer)",
             (int)BOARD_RGB_LED_GPIO,
#if CONFIG_AC_RGB_LED_ORDER_RGB
             "RGB"
#else
             "GRB"
#endif
    );
    return ESP_OK;
}

void device_hw_update_usb_pm_lock(void)
{
#if CONFIG_PM_ENABLE && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    if (s_usb_pm_lock == NULL || s_usb_pm_mutex == NULL) {
        return;
    }

    if (xSemaphoreTake(s_usb_pm_mutex, pdMS_TO_TICKS(20)) != pdTRUE) {
        return;
    }

    bool connected = usb_serial_jtag_is_connected();
    if (connected) {
        s_usb_disc_cnt = 0;
        if (!s_usb_pm_held) {
            if (esp_pm_lock_acquire(s_usb_pm_lock) == ESP_OK) {
                s_usb_pm_held = true;
                ESP_LOGI(TAG, "USB host connected: holding NO_LIGHT_SLEEP lock");
            }
        }
    } else if (s_usb_pm_held) {
        s_usb_disc_cnt++;
        if (s_usb_disc_cnt >= USB_DISCONNECT_CONFIRM) {
            if (esp_pm_lock_release(s_usb_pm_lock) == ESP_OK) {
                s_usb_pm_held = false;
                s_usb_disc_cnt = 0;
                ESP_LOGI(TAG, "USB host disconnected: released NO_LIGHT_SLEEP lock");
            }
        }
    } else {
        s_usb_disc_cnt = 0;
    }

    xSemaphoreGive(s_usb_pm_mutex);
#endif
}

uint32_t device_hw_read_battery_mv(void)
{
    if (s_adc_handle == NULL) {
        return 0;
    }

    int32_t raw_sum = 0;
    uint32_t valid_samples = 0;
    for (uint32_t i = 0; i < BAT_SAMPLE_COUNT; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc_handle, BAT_ADC_CHANNEL, &raw) == ESP_OK) {
            raw_sum += raw;
            valid_samples++;
        }
    }
    if (valid_samples == 0) {
        return 0;
    }

    int avg_raw = (int)(raw_sum / (int32_t)valid_samples);
    int pin_mv = 0;
    if (s_adc_cali_enabled && adc_cali_raw_to_voltage(s_adc_cali, avg_raw, &pin_mv) == ESP_OK) {
        /* Calibrated millivolts at GPIO1 */
    } else {
        /* Fallback approximation for 12 dB attenuation on ESP32-S3 (~3100 mV full scale) */
        pin_mv = (avg_raw * 3100) / 4095;
    }

    uint32_t vbat_mv = (uint32_t)pin_mv * BAT_DIVIDER_RATIO;
    bool current_low = s_low_battery;
    bool next_low = current_low;

    if (vbat_mv < BAT_CONNECTED_MIN_MV) {
        /* USB-only / no battery attached: suppress false low-battery alerts. */
        s_low_confirm_cnt = 0;
        next_low = false;
    } else if (!current_low) {
        if (vbat_mv <= (uint32_t)CONFIG_AC_LOW_BATTERY_MV) {
            if (s_low_confirm_cnt < BAT_LOW_CONFIRM_SAMPLES) {
                s_low_confirm_cnt++;
            }
            if (s_low_confirm_cnt >= BAT_LOW_CONFIRM_SAMPLES) {
                next_low = true;
            }
        } else {
            s_low_confirm_cnt = 0;
        }
    } else {
        /* Exit low-battery only after rising above threshold + hysteresis. */
        if (vbat_mv >= (uint32_t)CONFIG_AC_LOW_BATTERY_MV + BAT_LOW_HYSTERESIS_MV) {
            s_low_confirm_cnt = 0;
            next_low = false;
        }
    }

    if (s_led_mutex != NULL && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        bool state_changed = (s_low_battery != next_low);
        s_low_battery = next_low;
        if (state_changed && s_ir_blink_steps == 0 && s_led_timer != NULL) {
            if (next_low) {
                s_low_bat_phase_on = false;
                led_schedule_next_locked(10U);
            } else if (s_led_is_on) {
                led_schedule_next_locked(10U);
            } else {
                (void)esp_timer_stop(s_led_timer);
                s_low_bat_phase_on = false;
            }
        }
        xSemaphoreGive(s_led_mutex);
    } else {
        s_low_battery = next_low;
    }

    uint32_t diff = (vbat_mv > s_last_reported_mv)
                    ? (vbat_mv - s_last_reported_mv)
                    : (s_last_reported_mv - vbat_mv);
    if (s_last_reported_mv == 0 || diff >= BAT_REPORT_DELTA_MV || next_low != s_last_reported_low) {
        s_last_reported_mv = vbat_mv;
        s_last_reported_low = next_low;
        if (s_bat_cb != NULL) {
            s_bat_cb(vbat_mv, next_low, s_bat_cb_ctx);
        }
    }

    return vbat_mv;
}

static void battery_timer_cb(void *arg)
{
    (void)arg;
    device_hw_update_usb_pm_lock();
    (void)device_hw_read_battery_mv();
}

esp_err_t device_hw_init(void)
{
#if CONFIG_PM_ENABLE && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    s_usb_pm_mutex = xSemaphoreCreateMutexStatic(&s_usb_pm_mutex_buf);
    if (s_usb_pm_mutex != NULL) {
        esp_err_t pm_err = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "usb_jtag", &s_usb_pm_lock);
        if (pm_err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to create USB PM lock: %s", esp_err_to_name(pm_err));
        } else {
            device_hw_update_usb_pm_lock();
        }
    }
#endif

    esp_err_t adc_err = init_battery_adc();
    if (adc_err != ESP_OK) {
        ESP_LOGW(TAG, "Battery ADC init failed (%s); voltage display unavailable",
                 esp_err_to_name(adc_err));
    }

    esp_timer_create_args_t bat_timer_args = {
        .callback = battery_timer_cb,
        .name = "bat_mon",
    };
    if (esp_timer_create(&bat_timer_args, &s_bat_timer) == ESP_OK) {
        esp_timer_start_periodic(s_bat_timer,
                                 (uint64_t)CONFIG_AC_BAT_SAMPLE_INTERVAL_SEC * 1000000ULL);
    }

    esp_err_t led_err = init_status_led();
    if (led_err != ESP_OK) {
        ESP_LOGW(TAG, "WS2812B LED init failed (%s); LED feedback unavailable",
                 esp_err_to_name(led_err));
    }

    return (adc_err == ESP_OK || led_err == ESP_OK) ? ESP_OK : adc_err;
}

esp_err_t device_hw_register_battery_cb(device_hw_bat_cb_t cb, void *ctx)
{
    s_bat_cb = cb;
    s_bat_cb_ctx = ctx;
    if (cb != NULL && s_adc_handle != NULL) {
        (void)device_hw_read_battery_mv();
    }
    return ESP_OK;
}

void device_hw_blink_ir_tx(void)
{
    if (s_led_mutex == NULL || s_led_chan == NULL || s_led_timer == NULL) {
        return;
    }
    if (xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        /* 4 steps: ON (100 ms), OFF (100 ms), ON (100 ms), OFF (100 ms) */
        s_ir_blink_steps = 4U;
        led_schedule_next_locked(1U);
        xSemaphoreGive(s_led_mutex);
    }
}
