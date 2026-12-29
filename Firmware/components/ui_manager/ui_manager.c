/**
 * @file ui_manager.c
 * @brief LVGL 9 landscape (320x172) status dashboard rendered via esp_lvgl_port.
 *
 * Screen layout (320 x 172 px):
 *   - Top bar   (y=4,   h=26):  Wi-Fi IP/state | MQTT online/offline | Protocol tag
 *   - Left card (x=4,   w=140): Target temperature (36 pt) + mode-colored power badge
 *   - Right card(x=148, w=168): Mode, fan speed, swing state, and Phase 2 observed state
 *   - Footer    (y=144, h=24):  Active error, provisioning hint, last command ID, or NTP/reset info
 *
 * Threading:
 *   ui_manager_request_refresh() copies incoming snapshots into s_pending_snap under
 *   s_data_mutex and sets s_dirty=true. The 100 ms LVGL timer drains s_dirty inside
 *   the LVGL task so SPI DMA flushes are rate-limited and free of cross-task races.
 */

#include "ui_manager.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "sdkconfig.h"

#include "board_config.h"
#include "lcd_driver.h"

static const char *TAG = "ui_manager";

#define UI_REFRESH_PERIOD_MS    100U    /* Max 10 Hz dashboard update cadence while awake */
#define UI_DRAW_BUF_LINES       40U     /* Double-buffered DMA strip: 320 * 40 * 2 B = 25.6 KB x 2 */
#define UI_TASK_MAX_SLEEP_MS    30000U  /* Long idle sleep cap so LVGL stays quiet during Light Sleep */

static lv_display_t *s_disp = NULL;
static lv_timer_t *s_ui_timer = NULL;
static bool s_lvgl_stopped = false;     /* Guarded by lvgl_port_lock */
static StaticSemaphore_t s_data_mutex_buf;
static SemaphoreHandle_t s_data_mutex = NULL;

/* Double-buffered handoff fields guarded by s_data_mutex. */
static system_state_snapshot_t s_pending_snap;
static ui_mode_t s_pending_mode = UI_MODE_DASHBOARD;
static bool s_dirty = false;
static uint8_t s_saved_brightness = CONFIG_AC_LCD_DEFAULT_BRIGHTNESS;
static int64_t s_last_activity_us = 0;

/* Dashboard widgets */
static lv_obj_t *s_lbl_wifi = NULL;
static lv_obj_t *s_lbl_mqtt = NULL;
static lv_obj_t *s_lbl_proto = NULL;
static lv_obj_t *s_card_temp = NULL;
static lv_obj_t *s_lbl_temp = NULL;
static lv_obj_t *s_lbl_batt = NULL;
static lv_obj_t *s_lbl_pwr_badge = NULL;
static lv_obj_t *s_lbl_mode = NULL;
static lv_obj_t *s_lbl_fan = NULL;
static lv_obj_t *s_lbl_swing = NULL;
static lv_obj_t *s_lbl_obs = NULL;
static lv_obj_t *s_lbl_footer = NULL;

static void ui_wake_lvgl_if_stopped(void)
{
    if (s_disp == NULL) {
        return;
    }
    if (lvgl_port_lock(100)) {
        if (s_lvgl_stopped) {
            (void)lcd_driver_set_sleep(false);
            (void)lvgl_port_resume();
            s_lvgl_stopped = false;
        }
        if (s_ui_timer != NULL) {
            lv_timer_ready(s_ui_timer);
        }
        lv_obj_t *scr = lv_display_get_screen_active(s_disp);
        if (scr != NULL) {
            /* Triggers esp_lvgl_port display invalidate hook for immediate task wake. */
            lv_obj_invalidate(scr);
        }
        lvgl_port_unlock();
    }
}

static lv_color_t mode_accent_color(const ac_state_t *st)
{
    if (!st->power) {
        return lv_color_hex(0x4B5563); /* Slate gray */
    }
    switch (st->mode) {
        case AC_MODE_COOL:  return lv_color_hex(0x2563EB); /* Cool blue */
        case AC_MODE_HEAT:  return lv_color_hex(0xEA580C); /* Warm orange */
        case AC_MODE_DRY:   return lv_color_hex(0x0891B2); /* Cyan */
        case AC_MODE_FAN:   return lv_color_hex(0x16A34A); /* Green */
        case AC_MODE_AUTO:
        default:            return lv_color_hex(0x7C3AED); /* Purple */
    }
}

static void render_snapshot(const system_state_snapshot_t *snap, ui_mode_t mode, uint8_t brightness)
{
    if (mode == UI_MODE_IDLE) {
        (void)lcd_driver_set_sleep(true);
        if (!s_lvgl_stopped) {
            (void)lvgl_port_stop();
            s_lvgl_stopped = true;
        }
        return;
    }
    (void)lcd_driver_set_sleep(false);
    if (lcd_driver_get_backlight() == 0 && brightness > 0U) {
        lcd_driver_set_backlight(brightness);
    }

    /* Top bar: Wi-Fi status */
    if (!snap->wifi_configured) {
        lv_label_set_text(s_lbl_wifi, "WiFi: UNSET");
        lv_obj_set_style_text_color(s_lbl_wifi, lv_color_hex(0xF59E0B), LV_PART_MAIN);
    } else if (snap->wifi_connected) {
        lv_label_set_text_fmt(s_lbl_wifi, "WiFi: %s", snap->ip_addr);
        lv_obj_set_style_text_color(s_lbl_wifi, lv_color_hex(0x22C55E), LV_PART_MAIN);
    } else {
        lv_label_set_text(s_lbl_wifi, "WiFi: CONN...");
        lv_obj_set_style_text_color(s_lbl_wifi, lv_color_hex(0xF59E0B), LV_PART_MAIN);
    }

    /* Top bar: MQTT status */
    if (!snap->mqtt_configured) {
        lv_label_set_text(s_lbl_mqtt, "MQTT: UNSET");
        lv_obj_set_style_text_color(s_lbl_mqtt, lv_color_hex(0x9CA3AF), LV_PART_MAIN);
    } else if (snap->mqtt_connected) {
        lv_label_set_text(s_lbl_mqtt, "MQTT: ON");
        lv_obj_set_style_text_color(s_lbl_mqtt, lv_color_hex(0x22C55E), LV_PART_MAIN);
    } else {
        lv_label_set_text(s_lbl_mqtt, "MQTT: OFF");
        lv_obj_set_style_text_color(s_lbl_mqtt, lv_color_hex(0xEF4444), LV_PART_MAIN);
    }

    /* Top bar: Protocol label (show variant suffix when focused or switched) */
    const char *proto_label = snap->protocol_name;
    if (strcmp(snap->protocol_name, "gree_yaw1f") == 0) {
        proto_label = "YAW1F";
    } else if (strcmp(snap->protocol_name, "gree_ybofb") == 0) {
        proto_label = "YBOFB";
    }
    if (snap->focus_item == AC_FOCUS_PROTO) {
        lv_label_set_text_fmt(s_lbl_proto, "[%s]", proto_label);
        lv_obj_set_style_text_color(s_lbl_proto, lv_color_hex(0xFBBF24), LV_PART_MAIN);
    } else {
        lv_label_set_text(s_lbl_proto, proto_label);
        lv_obj_set_style_text_color(s_lbl_proto, lv_color_hex(0x60A5FA), LV_PART_MAIN);
    }

    /* Left temperature card */
    lv_color_t accent = mode_accent_color(&snap->target_state);
    lv_color_t focus_color = lv_color_hex(0xFBBF24);
    lv_obj_set_style_border_color(s_card_temp,
                                  (snap->focus_item == AC_FOCUS_TEMP) ? focus_color : accent,
                                  LV_PART_MAIN);
    lv_obj_set_style_border_width(s_card_temp,
                                  (snap->focus_item == AC_FOCUS_TEMP) ? 3 : 2,
                                  LV_PART_MAIN);

    if (snap->target_state.power) {
        lv_label_set_text_fmt(s_lbl_temp, "%u C", (unsigned)snap->target_state.temperature_c);
        lv_obj_set_style_text_color(s_lbl_temp, lv_color_hex(0xF9FAFB), LV_PART_MAIN);
        lv_label_set_text(s_lbl_pwr_badge, "POWER ON");
        lv_obj_set_style_bg_color(s_lbl_pwr_badge, accent, LV_PART_MAIN);
    } else {
        lv_label_set_text(s_lbl_temp, "OFF");
        lv_obj_set_style_text_color(s_lbl_temp, lv_color_hex(0x9CA3AF), LV_PART_MAIN);
        lv_label_set_text(s_lbl_pwr_badge, "STANDBY");
        lv_obj_set_style_bg_color(s_lbl_pwr_badge, lv_color_hex(0x374151), LV_PART_MAIN);
    }
    if (snap->battery_mv >= 1000U) {
        uint32_t volts = snap->battery_mv / 1000U;
        uint32_t centivolts = (snap->battery_mv % 1000U) / 10U;
        lv_label_set_text_fmt(s_lbl_batt, "BAT %lu.%02luV",
                              (unsigned long)volts, (unsigned long)centivolts);
        lv_obj_set_style_text_color(s_lbl_batt,
                                    snap->battery_low ? lv_color_hex(0xEF4444) : lv_color_hex(0x22C55E),
                                    LV_PART_MAIN);
    } else {
        lv_label_set_text(s_lbl_batt, "BAT --V");
        lv_obj_set_style_text_color(s_lbl_batt, lv_color_hex(0x9CA3AF), LV_PART_MAIN);
    }
    lv_obj_set_style_border_color(s_lbl_pwr_badge, focus_color, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_lbl_pwr_badge,
                                  (snap->focus_item == AC_FOCUS_POWER) ? 2 : 0,
                                  LV_PART_MAIN);

    /* Right detail card */
    bool f_mode = (snap->focus_item == AC_FOCUS_MODE);
    bool f_fan = (snap->focus_item == AC_FOCUS_FAN);
    bool f_swing = (snap->focus_item == AC_FOCUS_SWING);

    lv_label_set_text_fmt(s_lbl_mode, "%sMODE: %s",
                          f_mode ? "> " : "  ",
                          ac_mode_to_str(snap->target_state.mode));
    lv_obj_set_style_text_color(s_lbl_mode,
                                f_mode ? focus_color : lv_color_hex(0xE5E7EB),
                                LV_PART_MAIN);

    lv_label_set_text_fmt(s_lbl_fan, "%sFAN:  %s",
                          f_fan ? "> " : "  ",
                          ac_fan_to_str(snap->target_state.fan_speed));
    lv_obj_set_style_text_color(s_lbl_fan,
                                f_fan ? focus_color : lv_color_hex(0xE5E7EB),
                                LV_PART_MAIN);

    lv_label_set_text_fmt(s_lbl_swing, "%sSWING:%s%s",
                          f_swing ? "> " : "  ",
                          ac_swing_v_to_str(snap->target_state.swing_v),
                          snap->target_state.swing_h ? "+H" : "");
    lv_obj_set_style_text_color(s_lbl_swing,
                                f_swing ? focus_color : lv_color_hex(0xE5E7EB),
                                LV_PART_MAIN);

    lv_label_set_text_fmt(s_lbl_obs, "  OBS:  %s", state_observed_state_to_str(snap->observed_state));

    /* Bottom status / error bar */
    if (snap->focus_item != AC_FOCUS_NONE) {
        lv_label_set_text_fmt(s_lbl_footer, "[%s] 1x:Next 2x:Prev Hold:Edit",
                              state_focus_item_to_str(snap->focus_item));
        lv_obj_set_style_text_color(s_lbl_footer, focus_color, LV_PART_MAIN);
    } else if (snap->last_error[0] != '\0') {
        lv_label_set_text_fmt(s_lbl_footer, "ERR: %s", snap->last_error);
        lv_obj_set_style_text_color(s_lbl_footer, lv_color_hex(0xF87171), LV_PART_MAIN);
    } else if (!snap->wifi_configured || !snap->mqtt_configured) {
        lv_label_set_text(s_lbl_footer, "Setup WiFi/MQTT via USB console");
        lv_obj_set_style_text_color(s_lbl_footer, lv_color_hex(0xFBBF24), LV_PART_MAIN);
    } else if (snap->last_command_id[0] != '\0') {
        lv_label_set_text_fmt(s_lbl_footer, "CMD: %s [%s]",
                              snap->last_command_id,
                              state_command_state_to_str(snap->command_state));
        lv_obj_set_style_text_color(s_lbl_footer, lv_color_hex(0x93C5FD), LV_PART_MAIN);
    } else {
        lv_label_set_text_fmt(s_lbl_footer, "READY | NTP:%s | RST:%s",
                              snap->time_synced ? "OK" : "WAIT",
                              snap->reset_reason);
        lv_obj_set_style_text_color(s_lbl_footer, lv_color_hex(0x9CA3AF), LV_PART_MAIN);
    }
}

static void ui_refresh_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    system_state_snapshot_t local_snap;
    ui_mode_t local_mode = UI_MODE_DASHBOARD;
    uint8_t local_brightness = CONFIG_AC_LCD_DEFAULT_BRIGHTNESS;
    bool has_update = false;

    if (xSemaphoreTake(s_data_mutex, 0) == pdTRUE) {
#if CONFIG_AC_LCD_SLEEP_TIMEOUT_SEC > 0
        if (s_pending_mode != UI_MODE_IDLE && s_last_activity_us > 0) {
            int64_t idle_us = esp_timer_get_time() - s_last_activity_us;
            int64_t timeout_us = (int64_t)CONFIG_AC_LCD_SLEEP_TIMEOUT_SEC * 1000000LL;
            if (idle_us >= timeout_us) {
                s_pending_mode = UI_MODE_IDLE;
                s_dirty = true;
            }
        }
#endif
        if (s_dirty) {
            local_snap = s_pending_snap;
            local_mode = s_pending_mode;
            local_brightness = s_saved_brightness;
            s_dirty = false;
            has_update = true;
        }
        xSemaphoreGive(s_data_mutex);
    }

    if (has_update) {
        render_snapshot(&local_snap, local_mode, local_brightness);
    }
}

static void build_dashboard_ui(lv_display_t *disp)
{
    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0D1117), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_scrollable(scr, false);

    /* Top status bar (320 x 26) */
    lv_obj_t *top_bar = lv_obj_create(scr);
    lv_obj_set_size(top_bar, 312, 26);
    lv_obj_set_pos(top_bar, 4, 4);
    lv_obj_set_style_bg_color(top_bar, lv_color_hex(0x161B22), LV_PART_MAIN);
    lv_obj_set_style_border_width(top_bar, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(top_bar, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(top_bar, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(top_bar, false);

    s_lbl_wifi = lv_label_create(top_bar);
    lv_obj_set_style_text_font(s_lbl_wifi, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_lbl_wifi, LV_ALIGN_LEFT_MID, 8, 0);

    s_lbl_mqtt = lv_label_create(top_bar);
    lv_obj_set_style_text_font(s_lbl_mqtt, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_lbl_mqtt, LV_ALIGN_CENTER, 32, 0);

    s_lbl_proto = lv_label_create(top_bar);
    lv_obj_set_style_text_font(s_lbl_proto, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_proto, lv_color_hex(0x60A5FA), LV_PART_MAIN);
    lv_obj_align(s_lbl_proto, LV_ALIGN_RIGHT_MID, -8, 0);

    /* Left card: Temperature + Power badge (140 x 106) */
    s_card_temp = lv_obj_create(scr);
    lv_obj_set_size(s_card_temp, 140, 106);
    lv_obj_set_pos(s_card_temp, 4, 34);
    lv_obj_set_style_bg_color(s_card_temp, lv_color_hex(0x161B22), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_card_temp, 2, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_card_temp, lv_color_hex(0x4B5563), LV_PART_MAIN);
    lv_obj_set_style_radius(s_card_temp, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_card_temp, 6, LV_PART_MAIN);
    lv_obj_set_scrollable(s_card_temp, false);

    s_lbl_temp = lv_label_create(s_card_temp);
    lv_obj_set_style_text_font(s_lbl_temp, &lv_font_montserrat_36, LV_PART_MAIN);
    lv_obj_align(s_lbl_temp, LV_ALIGN_TOP_MID, 0, 2);

    s_lbl_batt = lv_label_create(s_card_temp);
    lv_obj_set_style_text_font(s_lbl_batt, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_batt, lv_color_hex(0x9CA3AF), LV_PART_MAIN);
    lv_obj_align(s_lbl_batt, LV_ALIGN_CENTER, 0, 12);

    s_lbl_pwr_badge = lv_label_create(s_card_temp);
    lv_obj_set_style_text_font(s_lbl_pwr_badge, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_pwr_badge, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_lbl_pwr_badge, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_lbl_pwr_badge, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_lbl_pwr_badge, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_lbl_pwr_badge, 3, LV_PART_MAIN);
    lv_obj_align(s_lbl_pwr_badge, LV_ALIGN_BOTTOM_MID, 0, -2);

    /* Right card: Mode / Fan / Swing / Observed (168 x 106) */
    lv_obj_t *card_info = lv_obj_create(scr);
    lv_obj_set_size(card_info, 168, 106);
    lv_obj_set_pos(card_info, 148, 34);
    lv_obj_set_style_bg_color(card_info, lv_color_hex(0x161B22), LV_PART_MAIN);
    lv_obj_set_style_border_width(card_info, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(card_info, lv_color_hex(0x30363D), LV_PART_MAIN);
    lv_obj_set_style_radius(card_info, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(card_info, 8, LV_PART_MAIN);
    lv_obj_set_scrollable(card_info, false);

    s_lbl_mode = lv_label_create(card_info);
    lv_obj_set_style_text_font(s_lbl_mode, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_mode, lv_color_hex(0xE5E7EB), LV_PART_MAIN);
    lv_obj_set_pos(s_lbl_mode, 2, 2);

    s_lbl_fan = lv_label_create(card_info);
    lv_obj_set_style_text_font(s_lbl_fan, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_fan, lv_color_hex(0xE5E7EB), LV_PART_MAIN);
    lv_obj_set_pos(s_lbl_fan, 2, 24);

    s_lbl_swing = lv_label_create(card_info);
    lv_obj_set_style_text_font(s_lbl_swing, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_swing, lv_color_hex(0xE5E7EB), LV_PART_MAIN);
    lv_obj_set_pos(s_lbl_swing, 2, 46);

    s_lbl_obs = lv_label_create(card_info);
    lv_obj_set_style_text_font(s_lbl_obs, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_obs, lv_color_hex(0x9CA3AF), LV_PART_MAIN);
    lv_obj_set_pos(s_lbl_obs, 2, 68);

    /* Bottom feedback bar (312 x 24) */
    lv_obj_t *bot_bar = lv_obj_create(scr);
    lv_obj_set_size(bot_bar, 312, 24);
    lv_obj_set_pos(bot_bar, 4, 144);
    lv_obj_set_style_bg_color(bot_bar, lv_color_hex(0x161B22), LV_PART_MAIN);
    lv_obj_set_style_border_width(bot_bar, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(bot_bar, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(bot_bar, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(bot_bar, false);

    s_lbl_footer = lv_label_create(bot_bar);
    lv_obj_set_style_text_font(s_lbl_footer, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_label_set_long_mode(s_lbl_footer, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lbl_footer, 296);
    lv_obj_align(s_lbl_footer, LV_ALIGN_LEFT_MID, 8, 0);
}

esp_err_t ui_manager_init(void)
{
    if (s_disp != NULL) {
        return ESP_OK;
    }

    s_data_mutex = xSemaphoreCreateMutexStatic(&s_data_mutex_buf);
    if (s_data_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_handle_t panel_handle = NULL;
    ESP_RETURN_ON_ERROR(lcd_driver_init(&io_handle, &panel_handle),
                        TAG, "lcd_driver_init failed");

    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_priority = 4;
    lvgl_cfg.task_stack = 6144;
    lvgl_cfg.task_max_sleep_ms = UI_TASK_MAX_SLEEP_MS;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&lvgl_cfg), TAG, "lvgl_port_init failed");

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .buffer_size = BOARD_LCD_H_RES * UI_DRAW_BUF_LINES,
        .double_buffer = true,
        .hres = BOARD_LCD_H_RES,
        .vres = BOARD_LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = {
            .swap_xy = true,
#if CONFIG_AC_LCD_ROTATION_270
            .mirror_x = false,
            .mirror_y = true,
#else
            .mirror_x = true,
            .mirror_y = false,
#endif
        },
        .flags = {
            .buff_dma = true,
            .swap_bytes = true,
        },
    };

    s_disp = lvgl_port_add_disp(&disp_cfg);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "lvgl_port_add_disp failed");
        return ESP_FAIL;
    }

    system_state_snapshot_t init_snap;
    state_manager_get_snapshot(&init_snap);

    xSemaphoreTake(s_data_mutex, portMAX_DELAY);
    s_pending_snap = init_snap;
    s_pending_mode = UI_MODE_DASHBOARD;
    s_last_activity_us = esp_timer_get_time();
    xSemaphoreGive(s_data_mutex);

    if (lvgl_port_lock(1000)) {
        build_dashboard_ui(s_disp);
        render_snapshot(&init_snap, UI_MODE_DASHBOARD, 0);
        s_ui_timer = lv_timer_create(ui_refresh_timer_cb, UI_REFRESH_PERIOD_MS, NULL);
        lvgl_port_unlock();
    }

    ESP_RETURN_ON_ERROR(lcd_driver_set_backlight(CONFIG_AC_LCD_DEFAULT_BRIGHTNESS),
                        TAG, "enable backlight failed");
    ESP_LOGI(TAG, "LVGL 9 landscape UI ready (%dx%d)", BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    return ESP_OK;
}

void ui_manager_request_refresh(const system_state_snapshot_t *snap)
{
    if (snap == NULL || s_data_mutex == NULL) {
        return;
    }
    if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        s_pending_snap = *snap;
        s_dirty = true;
        xSemaphoreGive(s_data_mutex);
    }
}

void ui_manager_set_mode(ui_mode_t mode)
{
    if (s_data_mutex == NULL) {
        return;
    }
    bool need_wake = false;
    if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        need_wake = (s_pending_mode == UI_MODE_IDLE && mode != UI_MODE_IDLE);
        s_pending_mode = mode;
        if (mode != UI_MODE_IDLE) {
            s_last_activity_us = esp_timer_get_time();
        }
        s_dirty = true;
        xSemaphoreGive(s_data_mutex);
    }
    if (need_wake) {
        ui_wake_lvgl_if_stopped();
    }
}

esp_err_t ui_manager_set_brightness(uint8_t percent)
{
    if (percent > 100U) {
        percent = 100U;
    }
    bool need_wake = false;
    if (s_data_mutex != NULL) {
        if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
            s_saved_brightness = percent;
            if (percent > 0U) {
                s_last_activity_us = esp_timer_get_time();
                if (s_pending_mode == UI_MODE_IDLE) {
                    s_pending_mode = UI_MODE_DASHBOARD;
                    s_dirty = true;
                    need_wake = true;
                }
            }
            xSemaphoreGive(s_data_mutex);
        }
    } else {
        s_saved_brightness = percent;
    }
    if (need_wake) {
        ui_wake_lvgl_if_stopped();
    }
    return lcd_driver_set_backlight(percent);
}

void ui_manager_notify_activity(void)
{
    if (s_data_mutex == NULL) {
        return;
    }
    bool need_wake = false;
    if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        s_last_activity_us = esp_timer_get_time();
        if (s_pending_mode == UI_MODE_IDLE) {
            s_pending_mode = UI_MODE_DASHBOARD;
            s_dirty = true;
            need_wake = true;
        }
        xSemaphoreGive(s_data_mutex);
    }
    if (need_wake) {
        ui_wake_lvgl_if_stopped();
    }
}

bool ui_manager_is_sleeping(void)
{
    if (s_data_mutex == NULL) {
        return false;
    }
    bool sleeping = false;
    if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        sleeping = (s_pending_mode == UI_MODE_IDLE);
        xSemaphoreGive(s_data_mutex);
    }
    return sleeping;
}
