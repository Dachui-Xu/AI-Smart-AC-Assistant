/**
 * @file mqtt_service.c
 * @brief ESP-IDF managed espressif/mqtt client wrapper with LWT, chunked RX, and telemetry heartbeat.
 *
 * Lifecycle & concurrency:
 *   - Client is created lazily only when BOTH Wi-Fi IP is up and a broker URI is configured.
 *   - All publish helpers hold s_lock across non-blocking esp_mqtt_client_enqueue() calls so
 *     runtime broker reconfiguration (mqtt_service_reload_config) cannot destroy s_client mid-call.
 *   - stop_and_destroy_client_locked() temporarily releases s_lock while waiting for
 *     esp_mqtt_client_stop() to avoid deadlocking against MQTT event callbacks.
 */

#include "mqtt_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mqtt_client.h"
#include "sdkconfig.h"
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif

#include "config_store.h"

static const char *TAG = "mqtt_service";

#define MQTT_TOPIC_MAX_LEN      64
#define MQTT_CMD_MAX_PAYLOAD    1024    /* Upper bound on incoming <prefix>/cmd JSON size */

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock = NULL;

static esp_mqtt_client_handle_t s_client = NULL;
static esp_timer_handle_t s_telemetry_timer = NULL;

static bool s_initialized = false;
static bool s_network_up = false;
static bool s_configured = false;
static bool s_connected = false;

static mqtt_config_data_t s_cfg;
static char s_topic_cmd[MQTT_TOPIC_MAX_LEN];
static char s_topic_state[MQTT_TOPIC_MAX_LEN];
static char s_topic_ack[MQTT_TOPIC_MAX_LEN];
static char s_topic_telemetry[MQTT_TOPIC_MAX_LEN];
static char s_topic_availability[MQTT_TOPIC_MAX_LEN];
static char s_client_id[32];            /* Unique per-device client ID derived from base MAC */

static mqtt_cmd_cb_t s_cmd_cb = NULL;
static void *s_cmd_cb_ctx = NULL;

/* Reassembly buffer for chunked MQTT command payloads (accessed only in MQTT event task). */
static char s_rx_buf[MQTT_CMD_MAX_PAYLOAD + 1];
static size_t s_rx_expected_len = 0;
static bool s_rx_overflow = false;
static bool s_rx_topic_match = false;

static void build_topics(const char *prefix)
{
    const char *p = (prefix != NULL && prefix[0] != '\0') ? prefix : CONFIG_AC_MQTT_TOPIC_PREFIX;
    snprintf(s_topic_cmd, sizeof(s_topic_cmd), "%s/cmd", p);
    snprintf(s_topic_state, sizeof(s_topic_state), "%s/state", p);
    snprintf(s_topic_ack, sizeof(s_topic_ack), "%s/ack", p);
    snprintf(s_topic_telemetry, sizeof(s_topic_telemetry), "%s/telemetry", p);
    snprintf(s_topic_availability, sizeof(s_topic_availability), "%s/availability", p);
}

static void telemetry_timer_cb(void *arg)
{
    (void)arg;
    if (!s_connected) {
        return;
    }
    wifi_ap_record_t ap_info;
    int8_t rssi = 0;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        rssi = ap_info.rssi;
    }
    mqtt_service_publish_telemetry(rssi);
}

static void handle_complete_cmd_payload(const char *payload, size_t len)
{
    ac_command_t cmd;
    char err_msg[64] = {0};

    esp_err_t parse_err = mqtt_codec_parse_command(payload, len, &cmd, err_msg, sizeof(err_msg));
    if (parse_err != ESP_OK) {
        ESP_LOGW(TAG, "Rejected malformed MQTT cmd (%s)", err_msg);
        mqtt_service_publish_ack(cmd.command_id, AC_ACK_INVALID, err_msg);
        return;
    }

    mqtt_cmd_cb_t cb = NULL;
    void *cb_ctx = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cb = s_cmd_cb;
    cb_ctx = s_cmd_cb_ctx;
    xSemaphoreGive(s_lock);

    if (cb == NULL) {
        mqtt_service_publish_ack(cmd.command_id, AC_ACK_ERROR, "controller_unready");
        return;
    }

    esp_err_t submit_err = cb(&cmd, cb_ctx);
    if (submit_err != ESP_OK) {
        ESP_LOGW(TAG, "Command queue rejected cmd '%s': %s",
                 cmd.command_id, esp_err_to_name(submit_err));
        mqtt_service_publish_ack(cmd.command_id, AC_ACK_ERROR, "queue_full");
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED: {
            ESP_LOGI(TAG, "Connected to MQTT broker (%s)", s_cfg.broker_uri);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_connected = true;
            xSemaphoreGive(s_lock);
            state_manager_set_mqtt_status(true, true);

            esp_mqtt_client_publish(event->client, s_topic_availability, "online", 6, 1, 1);
            int sub_id = esp_mqtt_client_subscribe(event->client, s_topic_cmd, 1);
            ESP_LOGI(TAG, "Subscribed to %s (msg_id=%d)", s_topic_cmd, sub_id);

            system_state_snapshot_t snap;
            state_manager_get_snapshot(&snap);
            mqtt_service_publish_state(&snap);
            break;
        }

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "Disconnected from MQTT broker");
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_connected = false;
            xSemaphoreGive(s_lock);
            state_manager_set_mqtt_status(s_configured, false);
            break;

        case MQTT_EVENT_DATA:
            if (event->current_data_offset == 0) {
                s_rx_overflow = false;
                s_rx_expected_len = (size_t)event->total_data_len;
                s_rx_topic_match = (event->topic != NULL &&
                                    (size_t)event->topic_len == strlen(s_topic_cmd) &&
                                    strncmp(event->topic, s_topic_cmd, (size_t)event->topic_len) == 0);
                if (s_rx_expected_len > MQTT_CMD_MAX_PAYLOAD) {
                    s_rx_overflow = true;
                }
            }

            if (!s_rx_topic_match) {
                break;
            }

            if (s_rx_overflow) {
                if ((size_t)(event->current_data_offset + event->data_len) >= s_rx_expected_len) {
                    ESP_LOGW(TAG, "MQTT command payload exceeded %u bytes",
                             (unsigned)MQTT_CMD_MAX_PAYLOAD);
                    mqtt_service_publish_ack("", AC_ACK_INVALID, "payload_too_large");
                }
                break;
            }

            if (event->data != NULL && event->data_len > 0 &&
                (size_t)(event->current_data_offset + event->data_len) <= MQTT_CMD_MAX_PAYLOAD) {
                memcpy(s_rx_buf + event->current_data_offset, event->data, (size_t)event->data_len);
            }

            if ((size_t)(event->current_data_offset + event->data_len) >= s_rx_expected_len) {
                s_rx_buf[s_rx_expected_len] = '\0';
                handle_complete_cmd_payload(s_rx_buf, s_rx_expected_len);
            }
            break;

        case MQTT_EVENT_ERROR:
            if (event->error_handle != NULL) {
                ESP_LOGE(TAG,
                         "MQTT error type=%d, tls_esp_err=0x%x, tls_stack_err=0x%x, sock_errno=%d, connack=%d",
                         (int)event->error_handle->error_type,
                         (unsigned)event->error_handle->esp_tls_last_esp_err,
                         (unsigned)event->error_handle->esp_tls_stack_err,
                         event->error_handle->esp_transport_sock_errno,
                         (int)event->error_handle->connect_return_code);
            }
            break;

        default:
            break;
    }
}

static void stop_and_destroy_client_locked(void)
{
    if (s_client != NULL) {
        esp_mqtt_client_handle_t old = s_client;
        s_client = NULL;
        s_connected = false;
        /* Release lock while stopping/destroying client to avoid blocking event callback. */
        xSemaphoreGive(s_lock);
        esp_mqtt_client_stop(old);
        esp_mqtt_client_destroy(old);
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

static esp_err_t create_and_start_client(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    stop_and_destroy_client_locked();

    if (!s_configured || !s_network_up) {
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }

    build_topics(s_cfg.topic_prefix);

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker = {
            .address = {
                .uri = s_cfg.broker_uri,
            },
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
            /* Ignored for plain mqtt://; verifies public CA chains (e.g. EMQX Cloud) on mqtts:// */
            .verification = {
                .crt_bundle_attach = esp_crt_bundle_attach,
            },
#endif
        },
        .credentials = {
            .client_id = s_client_id,
            .username = (s_cfg.username[0] != '\0') ? s_cfg.username : NULL,
            .authentication = {
                .password = (s_cfg.password[0] != '\0') ? s_cfg.password : NULL,
            },
        },
        .session = {
            .keepalive = 120,
            .last_will = {
                .topic = s_topic_availability,
                .msg = "offline",
                .msg_len = 7,
                .qos = 1,
                .retain = 1,
            },
        },
        .network = {
            .reconnect_timeout_ms = 5000,
            .timeout_ms = 10000,
        },
    };

    esp_mqtt_client_handle_t client = esp_mqtt_client_init(&mqtt_cfg);
    if (client == NULL) {
        xSemaphoreGive(s_lock);
        ESP_LOGE(TAG, "esp_mqtt_client_init failed for URI '%s'", s_cfg.broker_uri);
        return ESP_FAIL;
    }

    esp_err_t err = esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID,
                                                   mqtt_event_handler, NULL);
    if (err == ESP_OK) {
        err = esp_mqtt_client_start(client);
    }

    if (err != ESP_OK) {
        esp_mqtt_client_destroy(client);
        xSemaphoreGive(s_lock);
        ESP_LOGE(TAG, "Failed to start MQTT client: %s", esp_err_to_name(err));
        return err;
    }

    s_client = client;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "MQTT client starting (broker=%s, client_id=%s)",
             s_cfg.broker_uri, s_client_id);
    return ESP_OK;
}

esp_err_t mqtt_service_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_client_id, sizeof(s_client_id), "ac-ctrl-%02x%02x%02x",
             mac[3], mac[4], mac[5]);

    bool valid = false;
    ESP_RETURN_ON_ERROR(config_store_load_mqtt(&s_cfg, &valid),
                        TAG, "config_store_load_mqtt failed");
    s_configured = valid;
    build_topics(s_cfg.topic_prefix);
    state_manager_set_mqtt_status(s_configured, false);

    if (!s_configured) {
        ESP_LOGW(TAG, "MQTT broker not configured; use USB console: mqtt set <uri> [user] [pass]");
    }

#if CONFIG_AC_TELEMETRY_INTERVAL_SEC > 0
    esp_timer_create_args_t t_args = {
        .callback = telemetry_timer_cb,
        .name = "mqtt_telem",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&t_args, &s_telemetry_timer),
                        TAG, "telemetry timer create failed");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(
                            s_telemetry_timer,
                            (uint64_t)CONFIG_AC_TELEMETRY_INTERVAL_SEC * 1000000ULL),
                        TAG, "telemetry timer start failed");
#endif

    s_initialized = true;
    return ESP_OK;
}

esp_err_t mqtt_service_register_cmd_callback(mqtt_cmd_cb_t cb, void *ctx)
{
    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cmd_cb = cb;
    s_cmd_cb_ctx = ctx;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

void mqtt_service_on_network_state(bool network_up)
{
    if (!s_initialized) {
        return;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_network_up = network_up;
    if (!network_up) {
        stop_and_destroy_client_locked();
        xSemaphoreGive(s_lock);
        state_manager_set_mqtt_status(s_configured, false);
        return;
    }
    xSemaphoreGive(s_lock);

    create_and_start_client();
}

esp_err_t mqtt_service_reload_config(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    mqtt_config_data_t new_cfg;
    bool valid = false;
    ESP_RETURN_ON_ERROR(config_store_load_mqtt(&new_cfg, &valid),
                        TAG, "config_store_load_mqtt failed");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg = new_cfg;
    s_configured = valid;
    xSemaphoreGive(s_lock);

    state_manager_set_mqtt_status(s_configured, false);
    return create_and_start_client();
}

esp_err_t mqtt_service_publish_state(const system_state_snapshot_t *snap)
{
    if (!s_initialized || snap == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    int64_t uptime_s = esp_timer_get_time() / 1000000LL;
    int64_t epoch_s = (int64_t)time(NULL);
    char *json = mqtt_codec_format_state_json(snap, uptime_s, epoch_s);
    if (json == NULL) {
        return ESP_ERR_NO_MEM;
    }

    int msg_id = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_client != NULL && s_connected) {
        msg_id = esp_mqtt_client_enqueue(s_client, s_topic_state, json, 0, 1, 1, true);
    }
    xSemaphoreGive(s_lock);

    free(json);
    return (msg_id >= 0) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t mqtt_service_publish_ack(const char *command_id,
                                   ac_ack_status_t status,
                                   const char *error_msg)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    int64_t epoch_s = (int64_t)time(NULL);
    char *json = mqtt_codec_format_ack_json(command_id, status, error_msg, epoch_s);
    if (json == NULL) {
        return ESP_ERR_NO_MEM;
    }

    int msg_id = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_client != NULL && s_connected) {
        msg_id = esp_mqtt_client_enqueue(s_client, s_topic_ack, json, 0, 1, 0, true);
    }
    xSemaphoreGive(s_lock);

    free(json);
    return (msg_id >= 0) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t mqtt_service_publish_telemetry(int8_t rssi)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    int64_t uptime_s = esp_timer_get_time() / 1000000LL;
    int64_t epoch_s = (int64_t)time(NULL);
    char *json = mqtt_codec_format_telemetry_json(rssi,
                                                  esp_get_free_heap_size(),
                                                  esp_get_minimum_free_heap_size(),
                                                  uptime_s,
                                                  epoch_s);
    if (json == NULL) {
        return ESP_ERR_NO_MEM;
    }

    int msg_id = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_client != NULL && s_connected) {
        msg_id = esp_mqtt_client_enqueue(s_client, s_topic_telemetry, json, 0, 0, 0, false);
    }
    xSemaphoreGive(s_lock);

    free(json);
    return (msg_id >= 0) ? ESP_OK : ESP_ERR_INVALID_STATE;
}
