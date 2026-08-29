#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "system_reset.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "led/gpio_led.h"
#include "esp32_camera.h"
#include "mqtt_forwarder.h"

#include <esp_log.h>
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <cJSON.h>
#include <atomic>
#include <string>

#define TAG "XiaoEsp32S3Sense"

// Seeed Studio XIAO ESP32-S3 Sense: WiFi board with an OV2640/OV3660 camera and
// an onboard PDM microphone. No display, no speaker. The MQTT forwarder (see
// main/mqtt_forwarder.*) publishes the assistant's text reply to the broker.
// Default question asked when a photo is taken with the BOOT button.
static constexpr const char* kDefaultVisionQuestion =
    "คุณเห็นอะไรในภาพนี้? ช่วยอธิบายสั้นๆ";

// Appended to every vision question (BOOT button and MQTT "ask") to set the
// answer language. The vision endpoint receives no locale and otherwise defaults
// to Chinese. Change this string for a different language.
static constexpr const char* kAnswerLanguageHint =
    "\nตอบเป็นภาษาไทยเท่านั้น ห้ามตอบเป็นภาษาจีน。请务必用泰语回答，不要使用中文。";

class XiaoEsp32S3Sense : public WifiBoard {
private:
    Button boot_button_;
    Esp32Camera* camera_;
    GpioLed* led_ = nullptr;
    std::atomic<bool> capturing_{false};
    std::string capture_question_;          // question for the in-flight capture

    // Singleton pointer so the (context-free) MQTT "ask" C callback can reach us.
    static XiaoEsp32S3Sense* s_instance_;

    void InitializeButtons() {
        // Single click: snap a photo, get the vision description, print it to
        // the serial console, and publish it to MQTT. (While the device is
        // still starting up, a click instead enters Wi-Fi config mode.)
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            CapturePhotoAndExplain(kDefaultVisionQuestion);
        });
        // Double click: toggle the voice chat session.
        boot_button_.OnDoubleClick([this]() {
            Application::GetInstance().ToggleChatState();
        });
        // Long press: toggle the microphone (privacy mute). LED cue follows in
        // SetMicrophoneEnabled via OnStateChanged; add an explicit blink here.
        boot_button_.OnLongPress([this]() {
            auto& app = Application::GetInstance();
            bool target = !app.IsMicrophoneEnabled();
            app.SetMicrophoneEnabled(target);
            // 1 blink = mic ON, 2 blinks = mic muted (no speaker, so LED only).
            LedBlink(target ? 1 : 2, 150, 150);
        });
    }

    // Trigger a photo capture without going through the assistant, asking
    // `question` about the image via the vision endpoint. Runs the (blocking,
    // network-heavy) capture + upload on a dedicated worker task so the caller
    // (button task or MQTT task) is not blocked. A re-entry guard prevents overlap.
    void CapturePhotoAndExplain(const std::string& question) {
        bool expected = false;
        if (!capturing_.compare_exchange_strong(expected, true)) {
            ESP_LOGW(TAG, "Photo capture already in progress, ignoring request");
            return;
        }
        // The guard guarantees no other capture is running, so this is safe to
        // set here. Append the language hint so the vision endpoint answers in
        // Thai; it receives no locale and otherwise defaults to Chinese.
        capture_question_ =
            (question.empty() ? std::string(kDefaultVisionQuestion) : question)
            + kAnswerLanguageHint;
        xTaskCreate([](void* arg) {
            auto self = static_cast<XiaoEsp32S3Sense*>(arg);
            self->DoCaptureTask();
            self->capturing_.store(false);
            vTaskDelete(nullptr);
        }, "btn_photo", 1024 * 10, this, 4, nullptr);
    }

    // MQTT "ask" command: take a photo and ask `question` about it. Runs on the
    // MQTT client task; CapturePhotoAndExplain dispatches to a worker so this
    // returns immediately.
    void OnAskCommand(const std::string& question) {
        ESP_LOGI(TAG, "MQTT ask: %s", question.c_str());
        CapturePhotoAndExplain(question);
    }

    // LED feedback patterns (no speaker on this board, so the LED is the only
    // local feedback). All GpioLed calls are async (timer-driven); the worker
    // task delays between them so each pattern is visible, then restores the
    // LED to the current device state.
    // GpioLed::Blink is private, so blink manually with the public TurnOn/TurnOff.
    // This blocks, which is fine on the dedicated capture worker task.
    void LedBlink(int times, int on_ms, int off_ms) {
        if (!led_) return;
        led_->SetBrightness(100);
        for (int i = 0; i < times; ++i) {
            led_->TurnOn();
            vTaskDelay(pdMS_TO_TICKS(on_ms));
            led_->TurnOff();
            vTaskDelay(pdMS_TO_TICKS(off_ms));
        }
    }

    void LedError() {
        LedBlink(6, 80, 80);            // 6 rapid blinks = error
        if (led_) { led_->OnStateChanged(); }
    }

    void DoCaptureTask() {
        if (camera_ == nullptr) {
            ESP_LOGE(TAG, "No camera available");
            return;
        }

        // Solid ON while capturing + uploading.
        if (led_) { led_->SetBrightness(100); led_->TurnOn(); }

        ESP_LOGI(TAG, "Capturing photo...");
        if (!camera_->Capture()) {
            ESP_LOGE(TAG, "Camera capture failed");
            LedError();
            return;
        }

        // The vision/explain endpoint is provisioned by the xiaozhi.me server
        // during the session (McpServer::ParseCapabilities -> SetExplainUrl),
        // so the device must be connected/activated for this to succeed.
        // The question comes from the BOOT button (default) or the MQTT "ask"
        // command. Unlike the chat channel, the vision endpoint has no length
        // cap, so the question can be long.
        const std::string question = capture_question_;
        std::string result;
        try {
            result = camera_->Explain(question);
        } catch (const std::exception& e) {
            ESP_LOGE(TAG, "Explain failed: %s (is the device connected to xiaozhi.me?)", e.what());
            LedError();
            return;
        }

        // Explain() returns the server's JSON, e.g. {"success":true,"result":"..."}.
        // Extract the description text; fall back to the raw body on parse failure.
        std::string text = result;
        cJSON* root = cJSON_Parse(result.c_str());
        if (root != nullptr) {
            cJSON* r = cJSON_GetObjectItem(root, "result");
            if (cJSON_IsString(r)) {
                text = r->valuestring;
            }
            cJSON_Delete(root);
        }

        // Print on the serial console and forward to MQTT.
        ESP_LOGI(TAG, "==== Vision result: %s ====", text.c_str());
        mqtt_forwarder_publish(text.c_str());

        // 3 quick blinks = success, then restore the device-state LED.
        LedBlink(3, 120, 120);
        if (led_) { led_->OnStateChanged(); }
    }

    void InitializeCamera() {
        camera_config_t config = {};
        config.pin_d0 = CAMERA_PIN_D0;
        config.pin_d1 = CAMERA_PIN_D1;
        config.pin_d2 = CAMERA_PIN_D2;
        config.pin_d3 = CAMERA_PIN_D3;
        config.pin_d4 = CAMERA_PIN_D4;
        config.pin_d5 = CAMERA_PIN_D5;
        config.pin_d6 = CAMERA_PIN_D6;
        config.pin_d7 = CAMERA_PIN_D7;
        config.pin_xclk = CAMERA_PIN_XCLK;
        config.pin_pclk = CAMERA_PIN_PCLK;
        config.pin_vsync = CAMERA_PIN_VSYNC;
        config.pin_href = CAMERA_PIN_HREF;
        config.pin_sccb_sda = CAMERA_PIN_SIOD;
        config.pin_sccb_scl = CAMERA_PIN_SIOC;
        config.sccb_i2c_port = 0;
        config.pin_pwdn = CAMERA_PIN_PWDN;
        config.pin_reset = CAMERA_PIN_RESET;
        config.xclk_freq_hz = XCLK_FREQ_HZ;
        config.pixel_format = PIXFORMAT_RGB565;
        config.frame_size = FRAMESIZE_VGA;
        config.jpeg_quality = 12;
        config.fb_count = 1;
        config.fb_location = CAMERA_FB_IN_PSRAM;
        config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
        camera_ = new Esp32Camera(config);
        camera_->SetHMirror(false);
        camera_->SetVFlip(false);
    }

public:
    XiaoEsp32S3Sense() :
        boot_button_(BOOT_BUTTON_GPIO) {
        s_instance_ = this;
        // Onboard user LED (active-low, so invert). Kept as a member so the
        // photo-capture flow can drive it directly for feedback.
        led_ = new GpioLed(BUILTIN_LED_GPIO, 1);
        InitializeButtons();
        InitializeCamera();

        // MQTT "ask" command: take a photo and ask the given question via the
        // vision endpoint. Runs on the MQTT task; dispatch through the singleton.
        mqtt_forwarder_set_ask_handler([](const char* question) {
            if (s_instance_ != nullptr && question != nullptr && question[0] != '\0') {
                s_instance_->OnAskCommand(question);
            }
        });
    }

    virtual Led* GetLed() override {
        return led_;
    }

    virtual AudioCodec* GetAudioCodec() override {
        // PDM microphone input; speaker pins are NC (no audio output on the
        // XIAO Sense). NoAudioCodecSimplexPdm tolerates unused TX GPIOs.
        static NoAudioCodecSimplexPdm audio_codec(
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT,
            AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_DIN);
        return &audio_codec;
    }

    virtual Camera* GetCamera() override {
        return camera_;
    }
};

XiaoEsp32S3Sense* XiaoEsp32S3Sense::s_instance_ = nullptr;

DECLARE_BOARD(XiaoEsp32S3Sense);
