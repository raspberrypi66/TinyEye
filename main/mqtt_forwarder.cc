#include "mqtt_forwarder.h"
#include "system_info.h"

#include <string>
#include <algorithm>
#include <cstring>
#include <ctime>

#include <esp_log.h>
#include <mqtt_client.h>
#include <cJSON.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#define TAG "MqttForwarder"

// ----------------------------------------------------------------------------
// Module state. The handle is created once and reused; never reconnect per
// message. esp-mqtt is fully asynchronous, so a down broker never blocks the
// caller (and therefore never stalls the Xiaozhi WebSocket loop).
// ----------------------------------------------------------------------------
static esp_mqtt_client_handle_t s_client = nullptr;
static bool s_connected = false;          // updated from the mqtt event task
static std::string s_topic;               // "<prefix>/<device-id>/vision"  (publish)
static std::string s_ask_topic;           // "<prefix>/<device-id>/ask"     (subscribe)
static std::string s_mic_topic;           // "<prefix>/<device-id>/mic"     (subscribe)
static std::string s_device_id;           // MAC without colons
static mqtt_ask_handler_t s_ask_handler = nullptr;
static mqtt_mic_handler_t s_mic_handler = nullptr;

// Buffer for accumulating a streaming reply (sentence_start chunks). Only
// touched from the protocol task (begin/append/flush are sequential there),
// but guarded for safety since the connection state is set from another task.
static std::string s_buffer;
static SemaphoreHandle_t s_lock = nullptr;

static void Lock()   { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
static void Unlock() { if (s_lock) xSemaphoreGive(s_lock); }

static void mqtt_event_handler(void* handler_args, esp_event_base_t base,
                               int32_t event_id, void* event_data) {
    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED: {
            s_connected = true;
            ESP_LOGI(TAG, "Connected to broker, publishing to '%s'", s_topic.c_str());
            // Subscribe to the inbound topics: "ask" (take a photo + ask a
            // question via the vision endpoint) and "mic" (mute control).
            esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;
            esp_mqtt_client_subscribe(ev->client, s_ask_topic.c_str(), MQTT_FWD_QOS);
            esp_mqtt_client_subscribe(ev->client, s_mic_topic.c_str(), MQTT_FWD_QOS);
            ESP_LOGI(TAG, "Subscribed to '%s' and '%s'", s_ask_topic.c_str(), s_mic_topic.c_str());
            break;
        }
        case MQTT_EVENT_DISCONNECTED:
            s_connected = false;
            ESP_LOGW(TAG, "Disconnected from broker (will auto-reconnect)");
            break;
        case MQTT_EVENT_DATA: {
            esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;
            // Only handle complete, single-fragment messages.
            if (ev->topic == nullptr || ev->data_len != ev->total_data_len) {
                break;
            }
            auto topic_is = [ev](const std::string& t) {
                return (size_t)ev->topic_len == t.size() &&
                       strncmp(ev->topic, t.c_str(), ev->topic_len) == 0;
            };
            std::string payload(ev->data, ev->data_len);

            if (s_ask_handler != nullptr && topic_is(s_ask_topic)) {
                ESP_LOGI(TAG, "Ask received on '%s': %s", s_ask_topic.c_str(), payload.c_str());
                s_ask_handler(payload.c_str());
            } else if (s_mic_handler != nullptr && topic_is(s_mic_topic)) {
                // Parse on/off/toggle. Default to toggle for unrecognized values.
                int action = 2; // toggle
                if (payload == "on" || payload == "1" || payload == "true" || payload == "enable") {
                    action = 1;
                } else if (payload == "off" || payload == "0" || payload == "false" || payload == "disable" || payload == "mute") {
                    action = 0;
                }
                ESP_LOGI(TAG, "Mic command on '%s': %s (action=%d)", s_mic_topic.c_str(), payload.c_str(), action);
                s_mic_handler(action);
            }
            break;
        }
        case MQTT_EVENT_ERROR:
            ESP_LOGW(TAG, "MQTT error event");
            break;
        default:
            break;
    }
}

void mqtt_forwarder_set_ask_handler(mqtt_ask_handler_t handler) {
    s_ask_handler = handler;
}

void mqtt_forwarder_set_mic_handler(mqtt_mic_handler_t handler) {
    s_mic_handler = handler;
}

void mqtt_forwarder_init(void) {
    if (s_client != nullptr) {
        return; // already initialized
    }

    s_lock = xSemaphoreCreateMutex();

    // device id = Wi-Fi MAC without colons, e.g. "aabbccddeeff"
    s_device_id = SystemInfo::GetMacAddress();
    s_device_id.erase(std::remove(s_device_id.begin(), s_device_id.end(), ':'),
                      s_device_id.end());

    s_topic = std::string(MQTT_FWD_TOPIC_PREFIX) + "/" + s_device_id + "/vision";
    s_ask_topic = std::string(MQTT_FWD_TOPIC_PREFIX) + "/" + s_device_id + "/" + MQTT_FWD_ASK_TOPIC;
    s_mic_topic = std::string(MQTT_FWD_TOPIC_PREFIX) + "/" + s_device_id + "/" + MQTT_FWD_MIC_TOPIC;

    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = MQTT_FWD_BROKER_URI;
    if (sizeof(MQTT_FWD_USERNAME) > 1) {
        cfg.credentials.username = MQTT_FWD_USERNAME;
    }
    if (sizeof(MQTT_FWD_PASSWORD) > 1) {
        cfg.credentials.authentication.password = MQTT_FWD_PASSWORD;
    }
    // Keep it lightweight; let esp-mqtt manage reconnects in its own task.
    cfg.network.reconnect_timeout_ms = 10000;

    s_client = esp_mqtt_client_init(&cfg);
    if (s_client == nullptr) {
        ESP_LOGE(TAG, "esp_mqtt_client_init failed");
        return;
    }

    esp_mqtt_client_register_event(s_client, MQTT_EVENT_ANY, mqtt_event_handler, nullptr);

    esp_err_t err = esp_mqtt_client_start(s_client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_mqtt_client_start failed: %s", esp_err_to_name(err));
        return;
    }

    ESP_LOGI(TAG, "MQTT forwarder started, broker=%s topic=%s",
             MQTT_FWD_BROKER_URI, s_topic.c_str());
}

// Build { "device": "...", "text": "...", "ts": <epoch> } and publish it.
// Uses cJSON so the text is properly escaped for JSON.
static void publish_text(const std::string& text) {
    if (s_client == nullptr || text.empty()) {
        return;
    }

    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "device", s_device_id.c_str());
    cJSON_AddStringToObject(root, "text", text.c_str());
    cJSON_AddNumberToObject(root, "ts", (double)time(nullptr));

    char* payload = cJSON_PrintUnformatted(root);
    if (payload != nullptr) {
        // esp_mqtt_client_publish enqueues asynchronously and returns
        // immediately. A negative msg_id means it could not be enqueued (e.g.
        // broker down); it is logged and ignored, without blocking the caller.
        int msg_id = esp_mqtt_client_publish(s_client, s_topic.c_str(), payload,
                                             0, MQTT_FWD_QOS, MQTT_FWD_RETAIN);
        if (msg_id < 0) {
            ESP_LOGW(TAG, "Publish dropped (broker unreachable?), msg_id=%d", msg_id);
        } else {
            ESP_LOGI(TAG, "Published vision text to %s", s_topic.c_str());
        }
        cJSON_free(payload);
    }
    cJSON_Delete(root);
}

void mqtt_forwarder_publish(const char* text) {
    if (text == nullptr) {
        return;
    }
    publish_text(std::string(text));
}

void mqtt_forwarder_begin(void) {
    Lock();
    s_buffer.clear();
    Unlock();
}

void mqtt_forwarder_append(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return;
    }
    Lock();
    if (!s_buffer.empty()) {
        s_buffer += ' ';
    }
    s_buffer += text;
    Unlock();
}

void mqtt_forwarder_flush(void) {
    std::string text;
    Lock();
    text.swap(s_buffer);
    Unlock();
    publish_text(text);
}
