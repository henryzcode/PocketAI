# PocketAI

**English** | [简体中文](README_zh.md)

**PocketAI** is an open-source, pocket-sized AI voice assistant firmware built for **ESP32-S3-N16R8**. It combines offline neural-network wake-word detection (ESP-SR WakeNet9 + Chinese MultiNet7 + VadNet1), noise-resilient real-time speech transcription (Live STT), streaming OpenAI-compatible LLM dialogue, **offline local Chinese TTS** (`esp_tts` Xiaole) & cloud TTS over a MAX98357A I2S amplifier with instant **Barge-In** interruption, and an expressive 20 fps **RoboEyes animated face UI** on a 1.54" ST7789 IPS display.

---

## Features

- **Offline Multi-Wake-Word Detection (ESP-SR 2.6.2)**
  - Runs dual **WakeNet9** models (`你好小智` & `Hi, ESP`) alongside quantized Chinese **MultiNet7** (`小智小智` / `你好小智`) and **VadNet1** completely offline on the ESP32-S3.
  - Pre-packaged `models/srmodels.bin` flashes to the `0xC10000` `model` partition—no ESP-IDF menuconfig required.
- **Noise-Resilient Voice Input & Live STT**
  - **80 Hz high-pass filter** + single-stage **ESP-SR WebRTC NS** + adaptive ambient noise floor tracking (`snr_margin_db`, `speech_drop_db`) reject background room noise while staying responsive to soft speech.
  - **Pause-tolerant VAD** (`VadNet1`) and de-glitched speech continuation let you speak naturally without getting cut off or stuck in listening mode.
  - **Live STT while speaking**: uploads peak-normalized 16 kHz WAV snapshots to an OpenAI Whisper-compatible endpoint (e.g., Groq `whisper-large-v3-turbo`) so your spoken words appear live in the bottom subtitle strip.
- **Offline Local TTS + Cloud TTS & Instant Barge-In**
  - **Local Offline ESP-TTS (`tts.provider: "local"`, default)**: runs Espressif's on-device Chinese TTS engine (`esp_tts_chinese` + `models/esp_tts_voice_data_xiaole.dat` memory-mapped from `0x610000`) at 16 kHz with ~50 ms startup latency, zero API quota usage, and continuous zero-pause playback.
  - **Cloud TTS (`"cloud"` / `"auto"`)**: supports native Gemini TTS (`gemini-2.5-flash-preview-tts`) and any OpenAI-compatible `/v1/audio/speech` PCM/WAV endpoint with full PSRAM buffering for stutter-free playback.
  - **Synchronized Subtitle & Voice + `< 25 ms` Barge-In**: text reveals smoothly in sync with spoken audio, and saying the wake word mid-reply immediately stops playback and starts listening again.
- **Expressive Monochrome RoboEyes UI**
  - Pure black OLED-style palette on ST7789 (240×240) rendered via OPI PSRAM double-buffered `LGFX_Sprite` at 20 fps for zero flicker.
  - 8 animated eye states (`NEUTRAL`, `LISTENING`, `THINKING`, `SPEAKING`, `HAPPY`, `SAD`, `ANGRY`, `SLEEPY`) with smooth eased saccades, natural random blinking, and a clean 2-line centered UTF-8 subtitle/status strip (`efontCN_16` with missing-glyph sanitization).
- **Clean Configuration & Secret Separation**
  - All tunable parameters live in [`settings.json`](settings.json) and are validated and embedded automatically at build time.
  - Wi-Fi credentials and API keys live in a gitignored `.env` file (template in [`.env.example`](.env.example)).

---

## Architecture

```mermaid
flowchart LR
    MIC["INMP441 I2S Mic\n16 kHz / 32-bit Mono"] --> AI["AudioInput\n80 Hz HPF + Gain Shift\n(Core 0)"]
    AI --> AFE["ESP-SR AFE\nWebRTC NS + VadNet1\nWakeNet9 (x2)"]
    AFE --> DET["WakeEngine Detect\nChinese MultiNet7\n(Core 1)"]
    DET -->|Wake / Barge-In| FSM["Main Loop FSM\nIDLE / LISTENING / PROCESSING\n(Core 1)"]
    DET -->|Denoised 16 kHz PCM + VAD| VC["VoiceChat\nAdaptive VAD + PSRAM Buffer\n(Core 0 Worker)"]
    VC -->|16 kHz WAV| STT["Cloud STT\nWhisper-Compatible"]
    VC -->|SSE Stream| LLM["Cloud LLM\nOpenAI-Compatible"]
    VC --> TTS["TtsEngine\nLocal ESP-TTS (Xiaole)\nor Cloud TTS"]
    TTS -->|I2S TX| AMP["MAX98357A Amp\n3 W Speaker"]
    TTS -->|Synced Text Deltas| FSM
    STT -->|Live Draft & Final Text| FSM
    FSM --> UI["DisplayUI\n20 fps RoboEyes + Subtitles\nPSRAM LGFX_Sprite ST7789"]
```

---

## Hardware & Wiring

### Bill of Materials

| Component | Specification | Status |
| --- | --- | --- |
| MCU | ESP32-S3-N16R8-CAM (16 MB QIO Flash, 8 MB OPI PSRAM) | Active |
| Display | 1.54" ST7789 IPS LCD (240×240, SPI) | Active |
| Microphone | INMP441 Omnidirectional I2S MEMS Microphone | Active |
| Amplifier | MAX98357A I2S Digital Amplifier (3 W) + Speaker | Active |

### Verified GPIO Pinout

All hardware pins are locked in [`include/pins.h`](include/pins.h).

#### ST7789 Display (`SPI2_HOST`)

| ST7789 Pin | ESP32-S3 GPIO | Notes |
| --- | --- | --- |
| `VCC` | `3V3` | Shared 3.3 V rail |
| `GND` | `GND` | Common ground |
| `SCL` | `GPIO 10` | SPI SCLK (40 MHz write) |
| `SDA` | `GPIO 9` | SPI MOSI |
| `RST` | `GPIO 14` | Panel reset |
| `DC` | `GPIO 13` | Data / Command |
| `CS` | `GPIO 12` | Chip select |
| `BL` | `GPIO 11` | PWM backlight |

#### INMP441 Microphone (`I2S_NUM_0` RX, `<driver/i2s_std.h>`)

| INMP441 Pin | ESP32-S3 GPIO | Notes |
| --- | --- | --- |
| `VDD` | `3V3` | Shared 3.3 V rail |
| `GND` | `GND` | Common ground |
| `L/R` | `GND` | Fixed to left channel (`I2S_STD_SLOT_LEFT`) |
| `WS` | `GPIO 15` | Word select (LRCLK) |
| `SCK` | `GPIO 16` | Bit clock (BCLK) |
| `SD` | `GPIO 7` | Serial data out → ESP32 DIN |

#### MAX98357A Amplifier (`I2S_NUM_1` TX, `<driver/i2s_std.h>`)

| MAX98357A Pin | ESP32-S3 GPIO | Notes |
| --- | --- | --- |
| `VIN` | `5V` | 5 V power input |
| `GND` | `GND` | Common ground |
| `LRC` | `GPIO 4` | Left/Right word clock |
| `BCLK` | `GPIO 5` | Bit clock |
| `DIN` | `GPIO 6` | I2S audio data input |

---

## Project Structure

```text
PocketAI/
├── platformio.ini                       # ESP32-S3 QIO/OPI PSRAM, esp_sr_16.csv & SR model config
├── settings.json                        # All runtime-tunable audio, VAD, wake, TTS, chat & UI settings
├── .env.example                         # Template for Wi-Fi credentials and STT/LLM/TTS API keys
├── models/
│   ├── srmodels.bin                     # Pre-packed WakeNet9 (x2) + VadNet1 + MultiNet7 + FST (0xC10000)
│   └── esp_tts_voice_data_xiaole.dat    # Official Espressif offline Chinese TTS voice data (0x610000)
├── scripts/
│   ├── prebuild_config.py               # PlatformIO pre-build hook: embeds settings.json & parses .env
│   └── pack_sr_models.py                # Fetches official Espressif ESP-SR models and builds srmodels.bin
├── include/
│   ├── pins.h                           # Fixed hardware GPIO pin definitions
│   ├── app_settings.h                   # Parsed settings.json schema
│   ├── audio_input.h                    # INMP441 I2S RX driver interface
│   ├── audio_output.h                   # MAX98357A I2S TX driver interface (volume, wake chime, barge-in)
│   ├── wake_engine.h                    # Dual WakeNet9 + MultiNet7 + VadNet1 engine
│   ├── tts_engine.h                     # Offline ESP-TTS + Cloud TTS engine with synced text callback
│   ├── voice_chat.h                     # Adaptive VAD recorder, Live STT & streaming LLM client
│   └── display_ui.h                     # Monochrome RoboEyes animated face + subtitle UI
└── src/
    ├── main.cpp                         # Non-blocking state machine with barge-in & face expression sync
    ├── app_settings.cpp                 # cJSON parser for embedded settings.json
    ├── audio_input.cpp                  # I2S RX + 80 Hz HPF + gain shift
    ├── audio_output.cpp                 # I2S TX DMA playback with dynamic sample rate & instant stop
    ├── wake_engine.cpp                  # FreeRTOS dual-core AFE feed/detect tasks
    ├── tts_engine.cpp                   # Memory-mapped Xiaole offline TTS + Gemini/OpenAI cloud TTS
    ├── voice_chat.cpp                   # Persistent Core 0 worker, PSRAM audio buffer, WAV & HTTP/SSE client
    └── display_ui.cpp                   # 20 fps PSRAM LGFX_Sprite RoboEyes renderer & UTF-8 subtitle wrap
```

---

## Quick Start

### 1. Prerequisites

- [PlatformIO](https://platformio.org/) (VS Code extension or `pio` CLI)
- Python 3
- ESP32-S3-N16R8 board connected via USB-Serial/JTAG (e.g., `/dev/ttyACM0`)
- A **2.4 GHz Wi-Fi network** (ESP32-S3 does not support 5 GHz Wi-Fi)

### 2. Configure API Keys & Wi-Fi

Copy `.env.example` to `.env` and fill in your credentials (`.env` is gitignored and compiled into an ignored generated header `include/secrets_gen.h`):

```bash
cp .env.example .env
```

Example using **Groq** (Whisper STT) + **Google Gemini** (OpenAI-compatible LLM) + built-in **Local Offline TTS**:

```env
WIFI_SSID=Your_2.4G_WiFi
WIFI_PASSWORD=Your_Password

STT_API_URL=https://api.groq.com/openai/v1/audio/transcriptions
STT_API_KEY=gsk_your_groq_key
STT_MODEL=whisper-large-v3-turbo

LLM_API_URL=https://generativelanguage.googleapis.com/v1beta/openai/chat/completions
LLM_API_KEY=AIza_your_gemini_key
LLM_MODEL=gemini-2.5-flash
```

> Any OpenAI-compatible `/v1/audio/transcriptions`, `/v1/chat/completions`, and optional `/v1/audio/speech` endpoints work (Groq, Gemini, OpenAI, SiliconFlow, DeepSeek, Qwen, etc.).

### 3. Build, Flash & Monitor

First-time setup flashes both the firmware/SR models and the offline Chinese TTS voice dataset (`0x610000`):

```bash
# 1. Build and flash firmware + bootloader + partition table + models/srmodels.bin (0xC10000)
pio run -t upload

# 2. Flash offline Chinese TTS voice data to the spiffs partition (0x610000, one-time)
esptool --chip esp32s3 --port /dev/ttyACM0 --baud 921600 write-flash 0x610000 models/esp_tts_voice_data_xiaole.dat

# 3. Open serial monitor
pio device monitor
```

> **Tip:** Once `0x610000` (TTS voice data) and `0xC10000` (SR models) are flashed, iterating on code, `.env`, or `settings.json` only requires flashing `.pio/build/esp32-s3-devkitc-1/firmware.bin` to `0x10000`.

---

## Configuration (`settings.json`)

Every tunable parameter is centralized in [`settings.json`](settings.json). Edit and rebuild to apply:

| Section | Key | Default | Description |
| --- | --- | --- | --- |
| `lcd` | `brightness` / `rotation` | `200` / `0` | Backlight PWM (0–255) and display orientation |
| `audio` | `sample_rate` / `upload_sample_rate` | `16000` / `16000` | Mic capture rate and uploaded WAV sample rate |
| `audio` | `mic_gain_shift` / `hpf_enabled` | `14` / `true` | INMP441 32→16-bit right shift (`14`=+12 dB) and 80 Hz high-pass filter |
| `wake` | `wakenet_threshold` / `custom_wake_threshold` | `0.0` / `0.2` | WakeNet9 threshold (`0.0`=native) & MultiNet7 pinyin sensitivity |
| `wake` | `phrases` | `小智小智`, `你好小智` | Custom Chinese pinyin wake commands loaded into `mn7_cn` |
| `vad` | `mode` / `min_noise_ms` | `3` / `200` | VadNet1 aggressiveness (`0`–`4`) and silence debounce |
| `vad` | `energy_threshold_db` / `snr_margin_db` / `speech_drop_db` | `-48.0` / `5.5` / `18.0` | Adaptive noise floor gate and speech-end peak drop threshold |
| `vad` | `silence_timeout_ms` / `max_record_ms` | `850` / `12000` | Pause tolerance before finalizing utterance, and max turn length |
| `tts` | `enabled` / `provider` | `true` / `"local"` | Enable TTS; `"local"` (offline Xiaole), `"cloud"`, or `"auto"` |
| `tts` | `local_partition` / `local_speed` | `"spiffs"` / `3` | Partition holding `esp_tts_voice_data_xiaole.dat` and speech rate (`0`–`5`) |
| `tts` | `volume` / `wake_chime` / `speak_greeting` | `70` / `true` / `true` | Output volume (`0`–`100`), wake chime tone, and boot greeting playback |
| `chat` | `live_stt_enabled` / `live_stt_interval_ms` | `true` / `1600` | Enable real-time draft subtitle transcription while speaking |
| `chat` | `direct_audio` / `llm_stream` | `false` / `true` | Optional 1-step Gemini audio input; SSE token streaming |
| `ui` | `boot_text` / `stream_char_delay_ms` | `加载中……` / `20` | Boot splash text and subtitle reveal pace when TTS is off |

---

## Customizing Offline Wake Words

To add or change Chinese MultiNet7 wake phrases, edit `wake.phrases` in [`settings.json`](settings.json) with space-separated Mandarin pinyin (e.g., `"xiao zhi tong xue"`).

To repack `models/srmodels.bin` with different official Espressif WakeNet9 models (e.g., `wn9_hilexin`, `wn9_xiaoaitongxue`):

```bash
python3 scripts/pack_sr_models.py wn9_nihaoxiaozhi wn9_hiesp
```

The script fetches the official weights from `espressif/esp-sr`, bundles `vadnet1_medium`, `mn7_cn`, and a minimal `fst` table for fast (~1.5 s) boot, and verifies the binary fits within the `esp_sr_16.csv` 3.875 MB `model` partition.

---

## Roadmap

- [x] **Phase 1 — Hardware Bring-up & Offline Wake**: ST7789 + INMP441 (`driver/i2s_std.h`) + ESP-SR WakeNet9/MultiNet7/VadNet1
- [x] **Phase 2 — Voice Chat & Anti-Noise VAD**: Adaptive noise floor, Live STT, SSE streaming LLM, `settings.json` + `.env` workflow
- [x] **Phase 3 — Offline/Cloud TTS & RoboEyes UI**: MAX98357A (`GPIO 4/5/6`), on-device Chinese ESP-TTS + cloud fallback, instant Barge-In, and 20 fps RoboEyes animated face UI
- [ ] **Phase 4 — Phone Control**: BLE HID / Tasker & MacroDroid triggers for hands-free phone automation
