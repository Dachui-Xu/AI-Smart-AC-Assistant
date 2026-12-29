/**
 * @file wifi_manager.c
 * @brief Event-driven Wi-Fi STA manager with exponential-backoff reconnect and dual-server SNTP.
 *
 * Reconnect strategy:
 *   - Never blocks or loops inside WIFI_EVENT callbacks.
 *   - On WIFI_EVENT_STA_DISCONNECTED, arms a one-shot esp_timer starting at 2 s
 *     and doubling on each consecutive failure up to 30 s; resets back to 2 s
 *     once IP_EVENT_STA_GOT_IP succeeds.
 *   - Starts SNTP automatically on first IP acquisition (requires
 *     CONFIG_LWIP_SNTP_MAX_SERVERS=2 in sdkconfig.defaults).
 */

#include "wifi_manager.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "sdkconfig.h"

#include "state_manager.h"

static const char *TAG = "wifi_manager";

#define WIFI_BACKOFF_MIN_MS     2000U       /* Initial reconnect retry delay (2 s) */
#define WIFI_BACKOFF_MAX_MS     30000U      /* Cap reconnect retry interval at 30 s */

static esp_netif_t *s_sta_netif = NULL;
static esp_timer_handle_t s_reconnect_timer = NULL;
static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock = NULL;     /* Guards connection flags, backoff, and IP callback */

static bool s_initialized = false;
static bool s_wifi_started = false;
static bool s_configured = false;
static bool s_connected = false;
static bool s_sntp_started = false;
static bool s_time_synced = false;
static uint32_t s_backoff_ms = WIFI_BACKOFF_MIN_MS;

static wifi_got_ip_cb_t s_ip_cb = NULL;
static void *s_ip_cb_ctx = NULL;

static void sntp_sync_notification_cb(struct timeval *tv)
{
    (void)tv;
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_time_synced = true;
        xSemaphoreGive(s_lock);
    }
    state_manager_set_time_synced(true);
    ESP_LOGI(TAG, "SNTP time synchronized (epoch=%lld)", (long long)time(NULL));
}

static void start_sntp_once(void)
{
    if (s_sntp_started) {
        return;
    }

    esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        2, ESP_SNTP_SERVER_LIST(CONFIG_AC_SNTP_PRIMARY_SERVER, CONFIG_AC_SNTP_SECONDARY_SERVER));
    sntp_cfg.sync_cb = sntp_sync_notification_cb;

    esp_err_t err = esp_netif_sntp_init(&sntp_cfg);
    if (err == ESP_OK) {
        s_sntp_started = true;
        ESP_LOGI(TAG, "SNTP started (%s, %s)",
                 CONFIG_AC_SNTP_PRIMARY_SERVER, CONFIG_AC_SNTP_SECONDARY_SERVER);
    } else {
        ESP_LOGW(TAG, "esp_netif_sntp_init failed: %s", esp_err_to_name(err));
    }
}

static void reconnect_timer_cb(void *arg)
{
    (void)arg;
    bool should_connect = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    should_connect = s_configured && s_wifi_started && !s_connected;
    xSemaphoreGive(s_lock);

    if (should_connect) {
        ESP_LOGI(TAG, "Attempting Wi-Fi reconnect...");
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
            ESP_LOGW(TAG, "esp_wifi_connect returned %s", esp_err_to_name(err));
        }
    }
}

static void schedule_reconnect(void)
{
    uint32_t delay_ms = WIFI_BACKOFF_MIN_MS;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_configured || !s_wifi_started) {
        xSemaphoreGive(s_lock);
        return;
    }
    delay_ms = s_backoff_ms;
    if (s_backoff_ms < WIFI_BACKOFF_MAX_MS) {
        s_backoff_ms *= 2U;
        if (s_backoff_ms > WIFI_BACKOFF_MAX_MS) {
            s_backoff_ms = WIFI_BACKOFF_MAX_MS;
        }
    }
    xSemaphoreGive(s_lock);

    ESP_LOGW(TAG, "Wi-Fi disconnected, retrying in %u ms", (unsigned)delay_ms);
    esp_timer_stop(s_reconnect_timer);
    esp_timer_start_once(s_reconnect_timer, (uint64_t)delay_ms * 1000ULL);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_STA_START: {
                bool configured = false;
                xSemaphoreTake(s_lock, portMAX_DELAY);
                configured = s_configured;
                xSemaphoreGive(s_lock);
                if (configured) {
                    esp_wifi_connect();
                }
                break;
            }

            case WIFI_EVENT_STA_DISCONNECTED: {
                wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
                bool was_connected = false;
                bool configured = false;
                wifi_got_ip_cb_t cb = NULL;
                void *cb_ctx = NULL;

                xSemaphoreTake(s_lock, portMAX_DELAY);
                was_connected = s_connected;
                configured = s_configured;
                s_connected = false;
                cb = s_ip_cb;
                cb_ctx = s_ip_cb_ctx;
                xSemaphoreGive(s_lock);

                ESP_LOGW(TAG, "STA disconnected (reason=%u)",
                         disc != NULL ? (unsigned)disc->reason : 0U);
                state_manager_set_wifi_status(configured, false, 0, "");
                if (was_connected && cb != NULL) {
                    cb(false, cb_ctx);
                }
                schedule_reconnect();
                break;
            }

            default:
                break;
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        char ip_str[16] = {0};
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&event->ip_info.ip));

        wifi_ap_record_t ap_info;
        int8_t rssi = 0;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            rssi = ap_info.rssi;
        }

        wifi_got_ip_cb_t cb = NULL;
        void *cb_ctx = NULL;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_connected = true;
        s_backoff_ms = WIFI_BACKOFF_MIN_MS;
        cb = s_ip_cb;
        cb_ctx = s_ip_cb_ctx;
        xSemaphoreGive(s_lock);

        esp_timer_stop(s_reconnect_timer);
        ESP_LOGI(TAG, "Wi-Fi connected (IP=%s, RSSI=%d dBm)", ip_str, (int)rssi);
        state_manager_set_wifi_status(true, true, rssi, ip_str);
        start_sntp_once();

        if (cb != NULL) {
            cb(true, cb_ctx);
        }
    }
}

esp_err_t wifi_manager_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (s_sta_netif == NULL) {
        return ESP_FAIL;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "esp_wifi_init failed");

    esp_timer_create_args_t timer_args = {
        .callback = reconnect_timer_cb,
        .name = "wifi_reconn",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &s_reconnect_timer),
                        TAG, "esp_timer_create failed");

    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT,
                                                            ESP_EVENT_ANY_ID,
                                                            wifi_event_handler,
                                                            NULL,
                                                            NULL),
                        TAG, "register WIFI_EVENT failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT,
                                                            IP_EVENT_STA_GOT_IP,
                                                            wifi_event_handler,
                                                            NULL,
                                                            NULL),
                        TAG, "register IP_EVENT failed");

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set STA mode failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_MAX_MODEM), TAG, "set Wi-Fi PS failed");

    s_initialized = true;
    ESP_LOGI(TAG, "Wi-Fi manager initialized (PS=MAX_MODEM, listen_interval=%d)",
             CONFIG_AC_WIFI_LISTEN_INTERVAL);
    return ESP_OK;
}

esp_err_t wifi_manager_register_ip_callback(wifi_got_ip_cb_t cb, void *ctx)
{
    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_ip_cb = cb;
    s_ip_cb_ctx = ctx;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

static esp_err_t configure_sta_and_start(const wifi_credentials_t *creds)
{
    wifi_config_t wifi_cfg;
    memset(&wifi_cfg, 0, sizeof(wifi_cfg));
    size_t ssid_len = strnlen(creds->ssid, sizeof(wifi_cfg.sta.ssid));
    memcpy(wifi_cfg.sta.ssid, creds->ssid, ssid_len);
    size_t pass_len = strnlen(creds->password, sizeof(wifi_cfg.sta.password));
    memcpy(wifi_cfg.sta.password, creds->password, pass_len);
    wifi_cfg.sta.listen_interval = CONFIG_AC_WIFI_LISTEN_INTERVAL;
    wifi_cfg.sta.threshold.authmode = (creds->password[0] != '\0')
                                      ? WIFI_AUTH_WPA2_PSK
                                      : WIFI_AUTH_OPEN;
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.pmf_cfg.required = false;

    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg),
                        TAG, "esp_wifi_set_config failed");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_configured = true;
    s_backoff_ms = WIFI_BACKOFF_MIN_MS;
    bool already_started = s_wifi_started;
    xSemaphoreGive(s_lock);

    state_manager_set_wifi_status(true, false, 0, "");

    if (!already_started) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_wifi_started = true;
        xSemaphoreGive(s_lock);

        esp_err_t start_err = esp_wifi_start();
        if (start_err != ESP_OK) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_wifi_started = false;
            xSemaphoreGive(s_lock);
            ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(start_err));
            return start_err;
        }
    } else {
        esp_timer_stop(s_reconnect_timer);
        esp_wifi_disconnect();
        esp_wifi_connect();
    }

    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID '%s'", creds->ssid);
    return ESP_OK;
}

esp_err_t wifi_manager_start(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    wifi_credentials_t creds;
    bool valid = false;
    ESP_RETURN_ON_ERROR(config_store_load_wifi(&creds, &valid),
                        TAG, "config_store_load_wifi failed");

    if (!valid) {
        ESP_LOGW(TAG, "Wi-Fi not configured; use USB console command: wifi set <ssid> <password>");
        state_manager_set_wifi_status(false, false, 0, "");
        return ESP_OK;
    }

    return configure_sta_and_start(&creds);
}

esp_err_t wifi_manager_apply_credentials(const wifi_credentials_t *creds)
{
    if (!s_initialized || creds == NULL || creds->ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(config_store_save_wifi(creds), TAG, "save Wi-Fi credentials failed");
    return configure_sta_and_start(creds);
}

esp_err_t wifi_manager_clear_credentials(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(config_store_clear_wifi(), TAG, "clear Wi-Fi credentials failed");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_configured = false;
    s_connected = false;
    bool started = s_wifi_started;
    xSemaphoreGive(s_lock);

    esp_timer_stop(s_reconnect_timer);
    if (started) {
        esp_wifi_disconnect();
    }
    state_manager_set_wifi_status(false, false, 0, "");
    ESP_LOGI(TAG, "Wi-Fi credentials cleared");
    return ESP_OK;
}

bool wifi_manager_is_connected(void)
{
    if (s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool conn = s_connected;
    xSemaphoreGive(s_lock);
    return conn;
}

bool wifi_manager_is_time_synced(void)
{
    if (s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool synced = s_time_synced;
    xSemaphoreGive(s_lock);
    return synced;
}

int8_t wifi_manager_get_rssi(void)
{
    if (!wifi_manager_is_connected()) {
        return 0;
    }
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        return ap_info.rssi;
    }
    return 0;
}
