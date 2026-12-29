/**
 * @file ir_tx.c
 * @brief ESP32-S3 RMT infrared transmitter implementation (ESP-IDF v6 esp_driver_rmt).
 *
 * Signal chain:
 *   ir_pulse_t (mark_us / space_us)
 *     -> rmt_symbol_word_t (level0=1 for mark, level1=0 for space)
 *     -> RMT hardware 38 kHz / 33% carrier modulator
 *     -> BOARD_IR_TX_GPIO -> External transistor/MOSFET -> 940 nm IR LED
 *
 * Concurrency: all transmissions are serialized by s_tx_mutex so MQTT and CLI
 * callers never interleave carrier changes or pulse bursts on the same channel.
 */

#include "ir_driver.h"

#include <math.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_check.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "board_config.h"

static const char *TAG = "ir_tx";

#define IR_RMT_RESOLUTION_HZ    1000000U    /* 1 MHz tick -> 1 tick == 1 us (max 32767 us per half-symbol) */
#define IR_TX_DEFAULT_CARRIER   38000U      /* Standard AC IR carrier frequency (38 kHz) */
#define IR_TX_DEFAULT_DUTY      0.33f       /* 1/3 duty reduces LED average current while keeping peak optical power */
#define IR_TX_WAIT_TIMEOUT_MS   500U        /* Full Gree frame is ~140 ms; 500 ms guards against hardware stall */

static rmt_channel_handle_t s_tx_chan = NULL;
static rmt_encoder_handle_t s_copy_encoder = NULL;
static StaticSemaphore_t s_tx_mutex_buf;
static SemaphoreHandle_t s_tx_mutex = NULL;
static uint32_t s_active_carrier_hz = 0;
static float s_active_duty = 0.0f;

/* Static symbol buffer avoids heap allocation on the transmit path. */
static rmt_symbol_word_t s_tx_symbols[AC_IR_MAX_PULSES];

/* Program the RMT hardware carrier generator (channel must be disabled if already enabled). */
static esp_err_t configure_carrier(uint32_t carrier_hz, float duty_cycle)
{
    rmt_carrier_config_t carrier_cfg = {
        .frequency_hz = carrier_hz,
        .duty_cycle = duty_cycle,
        .flags = {
            /* Modulate carrier onto logical HIGH (mark); output pin inversion handles active-low drivers. */
            .polarity_active_low = false,
            .always_on = false,
        },
    };
    ESP_RETURN_ON_ERROR(rmt_apply_carrier(s_tx_chan, &carrier_cfg),
                        TAG, "rmt_apply_carrier failed");
    s_active_carrier_hz = carrier_hz;
    s_active_duty = duty_cycle;
    return ESP_OK;
}

esp_err_t ir_tx_init(void)
{
    if (s_tx_chan != NULL) {
        return ESP_OK;
    }

    s_tx_mutex = xSemaphoreCreateMutexStatic(&s_tx_mutex_buf);
    if (s_tx_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /*
     * 64 symbols = 1 RMT hardware memory block; the driver automatically
     * refills it via ping-pong interrupts for frames longer than 64 symbols
     * (e.g., Gree 70-symbol frames).
     */
    rmt_tx_channel_config_t tx_chan_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .gpio_num = BOARD_IR_TX_GPIO,
        .mem_block_symbols = 64,
        .resolution_hz = IR_RMT_RESOLUTION_HZ,
        .trans_queue_depth = 4,
        .flags = {
#if CONFIG_AC_IR_TX_ACTIVE_HIGH
            .invert_out = false,
#else
            .invert_out = true,
#endif
            .with_dma = false,
        },
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&tx_chan_cfg, &s_tx_chan),
                        TAG, "rmt_new_tx_channel failed");

    esp_err_t err = configure_carrier(IR_TX_DEFAULT_CARRIER, IR_TX_DEFAULT_DUTY);
    if (err != ESP_OK) {
        rmt_del_channel(s_tx_chan);
        s_tx_chan = NULL;
        return err;
    }

    rmt_copy_encoder_config_t copy_cfg = {};
    err = rmt_new_copy_encoder(&copy_cfg, &s_copy_encoder);
    if (err != ESP_OK) {
        rmt_del_channel(s_tx_chan);
        s_tx_chan = NULL;
        return err;
    }

    /*
     * Leave the RMT TX channel disabled until ir_tx_send_pulses() runs so the
     * driver does not permanently hold an APB/Light-sleep PM lock while idle.
     */
    ESP_LOGI(TAG, "IR TX initialized on GPIO%d (%u Hz, active-%s, on-demand RMT enable)",
             (int)BOARD_IR_TX_GPIO, (unsigned)IR_TX_DEFAULT_CARRIER,
             CONFIG_AC_IR_TX_ACTIVE_HIGH ? "high" : "low");
    return ESP_OK;
}

esp_err_t ir_tx_send_pulses(const ir_pulse_t *pulses, size_t count,
                            uint32_t carrier_hz, float duty_cycle)
{
    if (s_tx_chan == NULL || s_tx_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(ac_protocol_raw_validate(pulses, count),
                        TAG, "invalid IR pulse sequence");

    if (carrier_hz < 20000U || carrier_hz > 60000U ||
        duty_cycle <= 0.05f || duty_cycle >= 0.95f) {
        return ESP_ERR_INVALID_ARG;
    }

    if (xSemaphoreTake(s_tx_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = ESP_OK;

    if (carrier_hz != s_active_carrier_hz || fabsf(duty_cycle - s_active_duty) > 0.01f) {
        err = configure_carrier(carrier_hz, duty_cycle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to update carrier to %u Hz: %s",
                     (unsigned)carrier_hz, esp_err_to_name(err));
            xSemaphoreGive(s_tx_mutex);
            return err;
        }
    }

    for (size_t i = 0; i < count; i++) {
        s_tx_symbols[i].duration0 = pulses[i].mark_us;
        s_tx_symbols[i].level0 = 1;
        s_tx_symbols[i].duration1 = pulses[i].space_us;
        s_tx_symbols[i].level1 = 0;
    }

    rmt_transmit_config_t tx_cfg = {
        .loop_count = 0,
        .flags = {
            .eot_level = 0,
            .queue_nonblocking = false,
        },
    };

    /* rmt_enable() acquires the driver's PM lock for stable 38 kHz carrier timing. */
    err = rmt_enable(s_tx_chan);
    if (err == ESP_OK) {
        err = rmt_transmit(s_tx_chan, s_copy_encoder, s_tx_symbols,
                           count * sizeof(rmt_symbol_word_t), &tx_cfg);
        if (err == ESP_OK) {
            err = rmt_tx_wait_all_done(s_tx_chan, pdMS_TO_TICKS(IR_TX_WAIT_TIMEOUT_MS));
        }
        esp_err_t dis_err = rmt_disable(s_tx_chan);
        if (err == ESP_OK && dis_err != ESP_OK) {
            err = dis_err;
        }
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "IR transmit failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGD(TAG, "Transmitted %u IR pulses at %u Hz", (unsigned)count, (unsigned)carrier_hz);
    }

    xSemaphoreGive(s_tx_mutex);
    return err;
}
