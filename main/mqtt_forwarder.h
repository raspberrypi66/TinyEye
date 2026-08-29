#ifndef MQTT_FORWARDER_H
#define MQTT_FORWARDER_H

// ============================================================================
// MQTT Forwarder
//
// Independent MQTT client that publishes the assistant's text reply and vision
// results to an MQTT broker, and subscribes to inbound command topics. Runs
// alongside the Xiaozhi WebSocket/MQTT protocol connection and reuses the same
// Wi-Fi; it does not touch the audio path, OTA, wake-word logic, or the protocol
// client. esp-mqtt handles reconnection; a down broker does not block the caller.
// ============================================================================

// --------------------------------------------------------------------------
// Configuration
//
// To override any MQTT_FWD_* macro without committing it, copy
// config_secret.h.example to config_secret.h (gitignored) and define it there.
// config_secret.h is included below if present.
//
// The default broker (broker.emqx.io) is a shared public broker with no auth:
// anyone subscribing to the topic prefix can read what this device publishes.
// Use a private broker with TLS ("mqtts://host:8883") and credentials for
// non-public deployments.
// --------------------------------------------------------------------------
#if defined(__has_include)
#  if __has_include("config_secret.h")
#    include "config_secret.h"
#  endif
#endif

// Broker URI. Use "mqtt://host:port" for plain TCP (default 1883).
// For TLS, use "mqtts://host:port" (requires a CA cert).
#ifndef MQTT_FWD_BROKER_URI
#define MQTT_FWD_BROKER_URI   "mqtt://broker.emqx.io:1883"
#endif

// Optional broker credentials. Leave as "" if the broker is anonymous
// (the public broker.emqx.io is anonymous).
#ifndef MQTT_FWD_USERNAME
#define MQTT_FWD_USERNAME     ""
#endif
#ifndef MQTT_FWD_PASSWORD
#define MQTT_FWD_PASSWORD     ""
#endif

// Topic prefix. The final topics are:
//   publish (out):   "<prefix>/<device-id>/vision"
//   subscribe (in):  "<prefix>/<device-id>/ask"
// where <device-id> is the Wi-Fi MAC with colons stripped. On the shared public
// broker, use a unique prefix to avoid collisions.
#ifndef MQTT_FWD_TOPIC_PREFIX
#define MQTT_FWD_TOPIC_PREFIX "tinyeye"
#endif

// Inbound "ask" topic suffix: publishing text here makes the device take a photo
// and pass that text as the question to the vision endpoint (camera->Explain),
// then publish the answer to ".../vision". The vision endpoint is a single-turn
// call over the captured image and has no length limit on the question.
#ifndef MQTT_FWD_ASK_TOPIC
#define MQTT_FWD_ASK_TOPIC    "ask"
#endif

// Inbound microphone-control topic suffix. Publish "on"/"1"/"true",
// "off"/"0"/"false", or "toggle" to control the microphone mute state.
#ifndef MQTT_FWD_MIC_TOPIC
#define MQTT_FWD_MIC_TOPIC    "mic"
#endif

// QoS for published messages (0, 1, or 2). 1 = at-least-once.
#ifndef MQTT_FWD_QOS
#define MQTT_FWD_QOS          1
#endif

// Retain flag for published messages (0 = do not retain).
#ifndef MQTT_FWD_RETAIN
#define MQTT_FWD_RETAIN       0
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Initialize and start the MQTT client. Safe to call once at startup, after
// the network is up. Subsequent calls are no-ops. Never blocks on the broker.
void mqtt_forwarder_init(void);

// Publish a single text string immediately as a JSON payload:
//   { "device": "<id>", "text": "<text>", "ts": <epoch> }
// Safe to call even if the broker is down (message is dropped/queued by
// esp-mqtt without blocking). No-op if not initialized.
void mqtt_forwarder_publish(const char* text);

// --- Buffered API for streaming TTS replies ---
// A Xiaozhi reply arrives as one or more "sentence_start" chunks between a
// "tts" start and stop. Buffer the chunks and publish the complete reply once
// instead of one message per chunk.

// Clear the buffer and begin accumulating a new reply (call on tts "start").
void mqtt_forwarder_begin(void);

// Append one sentence/chunk to the buffer (call on each "sentence_start").
void mqtt_forwarder_append(const char* text);

// Publish the buffered reply (if any) as a single JSON message, then clear
// the buffer (call on tts "stop").
void mqtt_forwarder_flush(void);

// --- Inbound "ask" command ---
// Register a handler invoked when a message arrives on the inbound ask topic
// ("<prefix>/<device-id>/ask"). The handler receives the question text
// (null-terminated) and should take a photo and run it through the vision
// endpoint (camera->Explain) with that question. It runs on the MQTT client
// task, so the handler must not block; dispatch to a worker. Pass nullptr to
// disable.
typedef void (*mqtt_ask_handler_t)(const char* question);
void mqtt_forwarder_set_ask_handler(mqtt_ask_handler_t handler);

// Register a handler for the inbound microphone-control topic
// ("<prefix>/<device-id>/mic"). `action` is 0=off, 1=on, 2=toggle.
// Runs on the MQTT client task; the handler must not block.
typedef void (*mqtt_mic_handler_t)(int action);
void mqtt_forwarder_set_mic_handler(mqtt_mic_handler_t handler);

#ifdef __cplusplus
}
#endif

#endif // MQTT_FORWARDER_H
