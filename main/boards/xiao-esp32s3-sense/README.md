# TinyEye — XIAO ESP32-S3 Sense custom firmware

A custom xiaozhi-esp32 board built on the **Seeed Studio XIAO ESP32-S3 Sense**
(camera + onboard PDM microphone, **no display, no speaker**). It runs the
normal xiaozhi voice assistant and adds an independent **MQTT bridge** so the
device can be driven from, and report to, your own MQTT broker — a tiny AI "eye"
that snaps a photo, has the assistant describe it, and publishes the description.

The assistant is called **จ่อย (Joy)** — "จ่อย" means *tiny* in Thai, matching
TinyEye. The voice wake word is **"Hi Joy"**.

Use this as a starting point (`เพื่อใช้งานต่อยอด`) for camera + MQTT projects on
the XIAO S3.

## Hardware

| | |
|---|---|
| Board | Seeed Studio XIAO ESP32-S3 **Sense** |
| Camera | OV2640 / OV3660 (DVP) on the Sense expansion board |
| Mic | onboard PDM digital microphone |
| Output | **none** — no speaker/codec (TTS audio has nowhere to play; the LED is the only local feedback) |
| PSRAM | 8 MB OCT |

Pin map: see [`config.h`](./config.h). Board type: `CONFIG_BOARD_TYPE_XIAO_ESP32S3_SENSE`.

## Features

### BOOT button (`xiao_esp32s3_sense.cc`)
| Action | Result |
|---|---|
| **Single click** | Take a photo → ask xiaozhi.me to describe it → print to serial + publish to MQTT `.../vision`. (While still starting up, a click enters Wi-Fi config mode instead.) |
| **Double click** | Toggle the voice chat session. Or say the wake word **"Hi Joy"**. |
| **Long press** | Toggle the microphone (privacy mute). |

Photo capture runs on a dedicated worker task with a re-entry guard so the button
task never blocks.

### LED feedback (no speaker, so the LED is the only local cue)
- Solid ON — capturing + uploading
- 3 quick blinks — vision success
- 6 rapid blinks — error (capture/explain failed)
- 1 blink — mic ON, 2 blinks — mic muted

### MQTT bridge (`main/mqtt_forwarder.*`)
A **second, independent** MQTT client that runs alongside the xiaozhi
WebSocket/MQTT connection. It reuses the existing Wi-Fi, is fully async, and a
down/unreachable broker never blocks the assistant.

By default it connects to the **public** `broker.emqx.io:1883` (anonymous) with
topic prefix `tinyeye`, so it works out of the box. See
[Configuration](#configuration) to point it at your own broker.

Topics use `<device-id>` = the Wi-Fi MAC with colons stripped (e.g. `10b41de80aa8`).
The exact topics are printed to the serial log at startup.

| Direction | Topic | Payload |
|---|---|---|
| **out** | `tinyeye/<device-id>/vision` | JSON `{"device","text","ts"}` — the assistant's voice reply, or the answer to a photo/ask |
| **in** | `tinyeye/<device-id>/ask` | plain text — take a photo and ask this as the question about it; the answer is published to `.../vision` |
| **in** | `tinyeye/<device-id>/mic` | `on`/`off`/`toggle` (also `1/0`, `true/false`, `enable/disable/mute`) |

Voice-chat replies are buffered per TTS turn (`begin`/`append`/`flush`) so a
streamed reply is published as a single message, not fragment-by-fragment.

Example (public broker, no credentials needed):
```bash
# take a photo and ask a (possibly long) question about it
mosquitto_pub -h broker.emqx.io -p 1883 \
  -t "tinyeye/10b41de80aa8/ask" -m "มีพัสดุในตู้ไหม ถ้ามีช่วยอ่านชื่อผู้รับให้หน่อย"

# mute the mic
mosquitto_pub -h broker.emqx.io -p 1883 \
  -t "tinyeye/10b41de80aa8/mic" -m "off"

# watch answers / vision descriptions
mosquitto_sub -h broker.emqx.io -p 1883 -t 'tinyeye/#' -v
```

> ⚠️ **Privacy:** `broker.emqx.io` is a shared public broker. Anyone subscribing
> to your prefix can read what the device publishes. For anything private, use
> your own broker (e.g. EMQX Serverless) with TLS + credentials — see below.

## Configuration

**MQTT / secrets** — defaults live in
[`main/mqtt_forwarder.h`](../../mqtt_forwarder.h). To override the broker,
credentials, or topic prefix without committing secrets:

```bash
cp main/config_secret.h.example main/config_secret.h   # gitignored
# edit main/config_secret.h and #define the MQTT_FWD_* macros you need
```

`config_secret.h` is included automatically if present and takes precedence over
the defaults. For the public broker you can skip this step entirely.

**Wi-Fi** — not compiled in; the device provisions Wi-Fi at runtime. On first boot
(or after erasing NVS) it starts a `Xiaozhi-XXXX` Wi-Fi access point: connect to
it from a phone/laptop, open the captive portal, and enter your Wi-Fi SSID +
password. Credentials are stored in NVS on the device, never in the source tree.

## Add the device to the xiaozhi platform

The assistant (STT / LLM / TTS and the vision endpoint) runs on the xiaozhi.me
cloud, so the device must be registered to an agent before it responds.

1. Create an account and an agent at <https://xiaozhi.me> (console →
   **Agents** / 控制台 → 智能体).
2. Power the device and let it connect to Wi-Fi. On first activation it prints a
   6-digit code to the serial console:
   ```
   ==== Activation code: 123456 ====
   ```
   This board has no display or speaker, so the **serial log is the only place**
   to read the code (`idf.py -p <PORT> monitor`).
3. In the console open your agent → **Add device** (添加设备) and enter the
   6-digit code to bind this device to the agent.
4. The device finishes activation and is ready. Configure the agent's language,
   voice, and wake word on the platform (this build's local wake word is
   **"Hi Joy"**).

Once added, the agent's settings (persona, language, tools) apply to voice chat.
The `../ask` vision endpoint is provisioned automatically during the session.

## Why `../ask` (photo) instead of a plain text-chat topic

The xiaozhi protocol has **no dedicated text-query channel** (see
`docs/websocket.md` and `docs/mcp-protocol.md`):

- **WebSocket**: user input is audio → server STT. The only text field is
  `listen`/`state:"detect"`, meant for the wake word — the server length-caps it
  and rejects long text with *"Detect is only for wake words, do not send long
  texts."* So you cannot feed a free-text question into the voice chat.
- **MCP**: the backend is the client and calls **tools on the device**
  (`self.camera.take_photo`, `self.audio.set_microphone`, …); the device only
  sends notifications back. There is no device→LLM text channel.

The **vision endpoint** (`camera->Explain(question)`), however, is a normal HTTP
API that takes an arbitrary `question` field with **no length cap**. `../ask`
uses it: it snaps a photo and sends `{question, image}` to the vision model,
then publishes the answer. Caveats: the model always sees the captured image
(it is a VLM), and it is **single-turn** (no chat memory / persona / tools). For
richer control, expose an **MCP tool** the assistant calls by voice.

## Flashing

```bash
idf.py -p <PORT> flash monitor    # e.g. -p COM28
```

## Files

- `xiao_esp32s3_sense.cc` — board class (buttons, camera, LED, capture flow)
- `config.h` — pin map and audio/camera settings
- `../../mqtt_forwarder.{h,cc}` — the MQTT bridge (default config in the header)
- `../../config_secret.h.example` — template for local overrides/secrets (copy to `config_secret.h`)
- `../../application.cc` — MQTT init, mic handler, and TTS-reply forwarding hooks
