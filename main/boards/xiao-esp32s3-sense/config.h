#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

// ============================================================================
// Seeed Studio XIAO ESP32-S3 Sense
// ----------------------------------------------------------------------------
//  - Onboard PDM digital microphone (no I2S audio codec, NO speaker/output).
//  - OV2640 / OV3660 camera on the Sense expansion board (DVP interface).
//  - No display.
//  - 8MB OCT PSRAM (configured by sdkconfig.defaults.esp32s3).
//
// Pin assignments are from the Seeed Studio wiki:
//   https://wiki.seeedstudio.com/xiao_esp32s3_getting_started/
//   https://wiki.seeedstudio.com/xiao_esp32s3_camera_usage/
// ============================================================================

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// --- Audio ---
// Onboard PDM microphone. The XIAO Sense has no speaker or audio codec, so the
// speaker (TX) pins are left unconnected (GPIO_NUM_NC). NoAudioCodecSimplexPdm
// still creates the I2S TX channel, but it is routed to no physical pins, so
// TTS audio is not played.
#define AUDIO_I2S_MIC_GPIO_SCK  GPIO_NUM_42   // PDM microphone clock
#define AUDIO_I2S_MIC_GPIO_DIN  GPIO_NUM_41   // PDM microphone data
#define AUDIO_I2S_SPK_GPIO_BCLK GPIO_NUM_NC   // no speaker
#define AUDIO_I2S_SPK_GPIO_LRCK GPIO_NUM_NC   // no speaker
#define AUDIO_I2S_SPK_GPIO_DOUT GPIO_NUM_NC   // no speaker

// --- Buttons / LED ---
#define BUILTIN_LED_GPIO        GPIO_NUM_21   // onboard user LED (active low)
#define BOOT_BUTTON_GPIO        GPIO_NUM_0    // BOOT button
#define TOUCH_BUTTON_GPIO       GPIO_NUM_NC
#define VOLUME_UP_BUTTON_GPIO   GPIO_NUM_NC
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_NC

// --- Camera (OV2640 / OV3660 on the Sense expansion board, DVP) ---
#define CAMERA_PIN_PWDN     GPIO_NUM_NC
#define CAMERA_PIN_RESET    GPIO_NUM_NC
#define CAMERA_PIN_XCLK     GPIO_NUM_10
#define CAMERA_PIN_SIOD     GPIO_NUM_40   // CAM SDA
#define CAMERA_PIN_SIOC     GPIO_NUM_39   // CAM SCL

#define CAMERA_PIN_D7       GPIO_NUM_48   // DVP Y9
#define CAMERA_PIN_D6       GPIO_NUM_11   // DVP Y8
#define CAMERA_PIN_D5       GPIO_NUM_12   // DVP Y7
#define CAMERA_PIN_D4       GPIO_NUM_14   // DVP Y6
#define CAMERA_PIN_D3       GPIO_NUM_16   // DVP Y5
#define CAMERA_PIN_D2       GPIO_NUM_18   // DVP Y4
#define CAMERA_PIN_D1       GPIO_NUM_17   // DVP Y3
#define CAMERA_PIN_D0       GPIO_NUM_15   // DVP Y2
#define CAMERA_PIN_VSYNC    GPIO_NUM_38
#define CAMERA_PIN_HREF     GPIO_NUM_47
#define CAMERA_PIN_PCLK     GPIO_NUM_13

#define XCLK_FREQ_HZ        20000000

#endif  // _BOARD_CONFIG_H_
