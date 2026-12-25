/**
 * @file ir_rx.c
 * @brief DMA-backed ESP32-S3 RMT infrared receiver for remote capture and learning.
 *
 * Hardware assumptions:
 *   An external 38 kHz demodulated IR receiver (e.g., VS1838B / TSOP4838) already
 *   strips the 38 kHz carrier and outputs an active-LOW baseband envelope on
 *   BOARD_IR_RX_GPIO.
 *
 * Data flow:
 *   RMT RX DMA -> ir_rx_done_cb (ISR, minimal queue push)
 *              -> ir_rx_task (convert RMT symbols to mark/space pairs, cache last frame,
 *                             invoke user callback, re-arm RMT RX)
 */

#include "ir_driver.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "board_config.h"

static const char *TAG = "ir_rx";

#define IR_RX_RESOLUTION_HZ     1000000U    /* 1 MHz tick -> 1 tick == 1 us */
#define IR_RX_MIN_PULSE_NS      1250U       /* Reject short glitches (< 3187 ns ESP32-S3 HW limit) */
#define IR_RX_IDLE_THRESH_NS    30000000U   /* 30 ms end-of-frame idle: > Gree 19.98 ms gap, < 32.7 ms HW max */
#define IR_RX_TASK_STACK_SIZE   4096U
#define IR_RX_TASK_PRIORITY     4U

static rmt_channel_handle_t s_rx_chan = NULL;
static QueueHandle_t s_rx_evt_queue = NULL;
static TaskHandle_t s_rx_task = NULL;
static StaticSemaphore_t s_rx_mutex_buf;
static SemaphoreHandle_t s_rx_mutex = NULL;

static bool s_rx_running = false;
static ir_rx_frame_cb_t s_rx_cb = NULL;
static void *s_rx_cb_ctx = NULL;

/* DMA-capable internal SRAM buffer for RMT RX hardware transfer. */
DMA_ATTR static rmt_symbol_word_t s_rx_hw_buf[AC_IR_MAX_PULSES];

static ir_pulse_t s_work_pulses[AC_IR_MAX_PULSES];
static ir_pulse_t s_last_capture[AC_IR_MAX_PULSES];
static size_t s_last_capture_count = 0;

static const rmt_receive_config_t s_recv_cfg = {
    .signal_range_min_ns = IR_RX_MIN_PULSE_NS,
    .signal_range_max_ns = IR_RX_IDLE_THRESH_NS,
};

/*
 * RMT RX completion ISR: executes in interrupt context (IRAM_ATTR required when
 * flash cache may be disabled). Only forwards metadata to ir_rx_task via queue.
 */
static bool IRAM_ATTR ir_rx_done_cb(rmt_channel_handle_t channel,
                                    const rmt_rx_done_event_data_t *edata,
                                    void *user_data)
{
    (void)channel;
    (void)user_data;
    BaseType_t high_task_wakeup = pdFALSE;
    if (s_rx_evt_queue != NULL) {
        xQueueSendFromISR(s_rx_evt_queue, edata, &high_task_wakeup);
    }
    return high_task_wakeup == pdTRUE;
}

static size_t convert_rmt_to_pulses(const rmt_symbol_word_t *symbols, size_t num_symbols,
                                    ir_pulse_t *out_pulses, size_t max_pulses)
{
    /* Active-low 38 kHz receiver pulls LOW during IR mark bursts and idles HIGH. */
#if CONFIG_AC_IR_RX_ACTIVE_LOW
    const uint32_t mark_level = 0U;
#else
    const uint32_t mark_level = 1U;
#endif

    size_t out_n = 0;
    for (size_t i = 0; i < num_symbols && out_n < max_pulses; i++) {
        uint16_t mark = 0;
        uint16_t space = 0;

        if (symbols[i].level0 == mark_level) {
            mark = symbols[i].duration0;
            space = symbols[i].duration1;
        } else if (symbols[i].level1 == mark_level) {
            mark = symbols[i].duration1;
            space = 0;
        } else {
            continue;
        }

        if (mark == 0) {
            continue;
        }
        out_pulses[out_n].mark_us = mark;
        out_pulses[out_n].space_us = space;
        out_n++;
    }
    return out_n;
}

static void ir_rx_task(void *arg)
{
    (void)arg;
    rmt_rx_done_event_data_t rx_data;

    while (true) {
        if (xQueueReceive(s_rx_evt_queue, &rx_data, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        size_t pulse_count = convert_rmt_to_pulses(rx_data.received_symbols,
                                                   rx_data.num_symbols,
                                                   s_work_pulses,
                                                   AC_IR_MAX_PULSES);

        ir_rx_frame_cb_t cb = NULL;
        void *cb_ctx = NULL;
        bool should_rearm = false;

        xSemaphoreTake(s_rx_mutex, portMAX_DELAY);
        if (pulse_count > 0) {
            memcpy(s_last_capture, s_work_pulses, pulse_count * sizeof(ir_pulse_t));
            s_last_capture_count = pulse_count;
        }
        cb = s_rx_cb;
        cb_ctx = s_rx_cb_ctx;
        should_rearm = s_rx_running;
        xSemaphoreGive(s_rx_mutex);

        if (pulse_count > 0 && cb != NULL) {
            cb(s_work_pulses, pulse_count, cb_ctx);
        }

        if (should_rearm) {
            esp_err_t err = rmt_receive(s_rx_chan, s_rx_hw_buf, sizeof(s_rx_hw_buf), &s_recv_cfg);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Failed to re-arm RMT RX: %s", esp_err_to_name(err));
            }
        }
    }
}

esp_err_t ir_rx_init(void)
{
    if (s_rx_chan != NULL) {
        return ESP_OK;
    }

    s_rx_mutex = xSemaphoreCreateMutexStatic(&s_rx_mutex_buf);
    if (s_rx_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_rx_evt_queue = xQueueCreate(2, sizeof(rmt_rx_done_event_data_t));
    if (s_rx_evt_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    rmt_rx_channel_config_t rx_chan_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = IR_RX_RESOLUTION_HZ,
        .mem_block_symbols = 128,
        .gpio_num = BOARD_IR_RX_GPIO,
        .flags = {
            .invert_in = false,
            .with_dma = true,
        },
    };
    ESP_RETURN_ON_ERROR(rmt_new_rx_channel(&rx_chan_cfg, &s_rx_chan),
                        TAG, "rmt_new_rx_channel failed");

    /* Explicit pull mode avoids floating-pin false triggers when RX module is disconnected. */
#if CONFIG_AC_IR_RX_ACTIVE_LOW
    gpio_set_pull_mode(BOARD_IR_RX_GPIO, GPIO_PULLUP_ONLY);
#else
    gpio_set_pull_mode(BOARD_IR_RX_GPIO, GPIO_PULLDOWN_ONLY);
#endif

    rmt_rx_event_callbacks_t cbs = {
        .on_recv_done = ir_rx_done_cb,
    };
    esp_err_t err = rmt_rx_register_event_callbacks(s_rx_chan, &cbs, NULL);
    if (err != ESP_OK) {
        rmt_del_channel(s_rx_chan);
        s_rx_chan = NULL;
        return err;
    }

    BaseType_t ok = xTaskCreate(ir_rx_task, "ir_rx_task",
                                IR_RX_TASK_STACK_SIZE, NULL,
                                IR_RX_TASK_PRIORITY, &s_rx_task);
    if (ok != pdPASS) {
        rmt_del_channel(s_rx_chan);
        s_rx_chan = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "IR RX initialized on GPIO%d (DMA enabled, active-%s)",
             (int)BOARD_IR_RX_GPIO, CONFIG_AC_IR_RX_ACTIVE_LOW ? "low" : "high");
    return ESP_OK;
}

esp_err_t ir_rx_start(ir_rx_frame_cb_t cb, void *ctx)
{
    if (s_rx_chan == NULL || s_rx_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_rx_mutex, portMAX_DELAY);
    if (s_rx_running) {
        s_rx_cb = cb;
        s_rx_cb_ctx = ctx;
        xSemaphoreGive(s_rx_mutex);
        return ESP_OK;
    }

    s_rx_cb = cb;
    s_rx_cb_ctx = ctx;
    xQueueReset(s_rx_evt_queue);

    esp_err_t err = rmt_enable(s_rx_chan);
    if (err == ESP_OK) {
        err = rmt_receive(s_rx_chan, s_rx_hw_buf, sizeof(s_rx_hw_buf), &s_recv_cfg);
        if (err != ESP_OK) {
            rmt_disable(s_rx_chan);
        }
    }

    if (err == ESP_OK) {
        s_rx_running = true;
    }
    xSemaphoreGive(s_rx_mutex);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "IR RX capture started");
    }
    return err;
}

esp_err_t ir_rx_stop(void)
{
    if (s_rx_chan == NULL || s_rx_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_rx_mutex, portMAX_DELAY);
    if (!s_rx_running) {
        xSemaphoreGive(s_rx_mutex);
        return ESP_OK;
    }
    s_rx_running = false;
    s_rx_cb = NULL;
    s_rx_cb_ctx = NULL;
    esp_err_t err = rmt_disable(s_rx_chan);
    xSemaphoreGive(s_rx_mutex);

    ESP_LOGI(TAG, "IR RX capture stopped");
    return err;
}

bool ir_rx_is_running(void)
{
    if (s_rx_mutex == NULL) {
        return false;
    }
    xSemaphoreTake(s_rx_mutex, portMAX_DELAY);
    bool running = s_rx_running;
    xSemaphoreGive(s_rx_mutex);
    return running;
}

bool ir_rx_get_last_capture(ir_pulse_t *out_pulses, size_t max_pulses, size_t *out_count)
{
    if (s_rx_mutex == NULL || out_pulses == NULL || out_count == NULL) {
        return false;
    }
    *out_count = 0;

    xSemaphoreTake(s_rx_mutex, portMAX_DELAY);
    bool has_data = (s_last_capture_count > 0 && s_last_capture_count <= max_pulses);
    if (has_data) {
        memcpy(out_pulses, s_last_capture, s_last_capture_count * sizeof(ir_pulse_t));
        *out_count = s_last_capture_count;
    }
    xSemaphoreGive(s_rx_mutex);
    return has_data;
}
