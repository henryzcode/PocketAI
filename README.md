# PocketAI

**English** | [简体中文](README_zh.md)

**PocketAI** is an open-source, pocket-sized AI voice assistant firmware built for **ESP32-S3-N16R8**. It combines offline neural-network wake-word detection (ESP-SR WakeNet9 + Chinese MultiNet7 + VadNet1), real-time speech transcription while speaking, streaming OpenAI-compatible LLM replies, and a flicker-free monochrome WhatsApp-style chat interface on a 1.54" ST7789 IPS display.

---

## Features

- **Offline Multi-Wake-Word Detection (ESP-SR 2.6.2)**
  - Runs dual **WakeNet9** models (`你好小智` & `Hi, ESP`) alongside quantized Chinese **MultiNet7** (`小智小智` / `你好小智`) and **VadNet1** completely offline on the ESP32-S3.
  - Pre-packaged `models/srmodels.bin` flashes automatically to the `0xC10000` `model` partition—no ESP-IDF menuconfig required.
- **Natural Conversation Flow**
  - **Wake-word tail guard** (`wake_guard_ms`) prevents premature triggering immediately after waking.
  - **Pause-tolerant VAD** (`VadNet1` with configurable energy floor and silence timeout) lets you pause naturally mid-sentence without getting cut off.
  - **Live STT while speaking**: streams periodic 8 kHz WAV snapshots to an OpenAI Whisper-compatible endpoint (e.g., Groq `whisper-large-v3-turbo`) so your message appears and updates live in the right-hand chat bubble as you talk.
  - **Token-by-token streaming LLM**: parses HTTP/1.1 chunked SSE (`stream: true`) and renders replies character-by-character with smooth UTF-8 wrapping (supports Gemini, Groq, OpenAI, DeepSeek, Qwen, or any OpenAI-compatible API, plus optional 1-step Gemini direct-audio mode).
- **Minimalist Monochrome Chat UI**
  - Pure black background, crisp white `efontCN_16` Chinese/ASCII text, left/right WhatsApp-style rounded bubbles, automatic scrolling, and PSRAM double-buffered `LGFX_Sprite` rendering for zero flicker.
- **Clean Configuration & Secret Separation**
  - All tunable parameters live in [`settings.json`](settings.json) and are validated and embedded automatically at build time.
  - Wi-Fi credentials and API keys live in a gitignored `.env` file (template in [`.env.example`](.env.example)).

---

## Architecture

```mermaid
flowchart LR
    MIC["INMP441 I2S Mic\n16 kHz / 32-bit Mono"] --> AI["AudioInput\nDC Block + Gain Shift\n(Core 0)"]
    AI --> AFE["ESP-SR AFE\nWebRTC NS + VadNet1\nWakeNet9 (x2)"]
    AFE --> DET["WakeEngine Detect\nChinese MultiNet7\n(Core 1)"]
    DET -->|Wake Event| FSM["Main Loop FSM\nIDLE / LISTENING / PROCESSING"]
    DET -->|Denoised 16 kHz PCM + VAD| VC["VoiceChat\nPSRAM Ring + Pre-roll"]
    VC -->|8 kHz WAV Snapshots| STT["Cloud STT\nWhisper-Compatible"]
    STT -->|Live Draft & Final Text| FSM
    VC -->|SSE Stream| LLM["Cloud LLM\nOpenAI-Compatible"]
    LLM -->|Token Deltas| FSM
    FSM --> UI["DisplayUI\nPSRAM LGFX_Sprite\nST7789 240x240 SPI"]
```

---

## Hardware & Wiring

### Bill of Materials

| Component | Specification | Status |
| --- | --- | --- |
| MCU | ESP32-S3-N16R8-CAM (16 MB QIO Flash, 8 MB OPI PSRAM) | Active |
| Display | 1.54" ST7789 IPS LCD (240×240, SPI) | Active |
| Microphone | INMP441 Omnidirectional I2S MEMS Microphone | Active |
| Amplifier | MAX98357A I2S Digital Amplifier (3 W) | Reserved (Phase 3 TTS) |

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

#### MAX98357A Amplifier (Reserved for TTS)

| MAX98357A Pin | ESP32-S3 GPIO | Notes |
| --- | --- | --- |
| `VIN` | `5V` | Power input |
| `LRC` | `GPIO 4` | Reserved |
| `BCLK` | `GPIO 5` | Reserved |
| `DIN` | `GPIO 6` | Reserved |

---

## Project Structure

```text
PocketAI/
├── platformio.ini             # ESP32-S3 QIO/OPI PSRAM, esp_sr_16.csv & SR model image config
├── settings.json              # All runtime-tunable audio, VAD, wake, chat, UI & network settings
├── .env.example               # Template for Wi-Fi credentials and STT/LLM API keys
├── models/
│   └── srmodels.bin           # Pre-packed WakeNet9 (x2) + VadNet1 + Chinese MultiNet7 + FST
├── scripts/
│   ├── prebuild_config.py     # PlatformIO pre-build hook: embeds settings.json & parses .env
│   └── pack_sr_models.py      # Fetches official Espressif ESP-SR models and builds srmodels.bin
├── include/
│   ├── pins.h                 # Fixed hardware GPIO pin definitions
│   ├── app_settings.h         # Parsed settings.json schema
│   ├── audio_input.h          # INMP441 I2S driver interface
│   ├── wake_engine.h          # Dual WakeNet9 + MultiNet7 + VadNet1 engine
│   ├── voice_chat.h           # VAD recorder, Live STT, and SSE streaming LLM client
│   └── display_ui.h           # Monochrome WhatsApp-style LovyanGFX UI
└── src/
    ├── main.cpp               # Non-blocking application state machine
    ├── app_settings.cpp       # cJSON parser for embedded settings.json
    ├── audio_input.cpp        # I2S standard-mode RX + DC blocker + gain shift
    ├── wake_engine.cpp        # FreeRTOS dual-core AFE feed/detect tasks
    ├── voice_chat.cpp         # PSRAM audio buffer, 8 kHz WAV encoder, HTTP/SSE client
    └── display_ui.cpp         # PSRAM LGFX_Sprite chat renderer with UTF-8 wrapping & typewriter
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

Example using **Groq** (Whisper STT) + **Google Gemini** (OpenAI-compatible LLM):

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

> Any OpenAI-compatible `/v1/audio/transcriptions` and `/v1/chat/completions` endpoints work (OpenAI, Groq, Gemini, SiliconFlow, DeepSeek, Qwen, etc.).

### 3. Build, Flash & Monitor

```bash
pio run -t upload && pio device monitor
```

PlatformIO automatically:
1. Validates `settings.json` and parses `.env` via `scripts/prebuild_config.py`.
2. Flashes `bootloader.bin`, `esp_sr_16.csv` partition table, `firmware.bin` (`0x10000`), and `models/srmodels.bin` (`0xC10000`).

> **Tip:** After the first full upload, if you only edit code, `.env`, or `settings.json` (without changing `models/srmodels.bin`), `pio run -t upload` works directly—or you can flash only `firmware.bin` to `0x10000` with `esptool` for faster iterations.

---

## Configuration (`settings.json`)

Every tunable parameter is centralized in [`settings.json`](settings.json). Edit and rebuild to apply:

| Section | Key | Default | Description |
| --- | --- | --- | --- |
| `lcd` | `brightness` / `rotation` | `200` / `0` | Backlight PWM (0–255) and display orientation |
| `audio` | `sample_rate` / `upload_sample_rate` | `16000` / `8000` | Mic capture rate and uploaded WAV rate (8 kHz halves upload size) |
| `audio` | `mic_gain_shift` | `14` | Right-shift for INMP441 32→16-bit conversion (`16`=0 dB, `15`=+6 dB, `14`=+12 dB) |
| `wake` | `wakenet_threshold` | `0.0` | WakeNet9 threshold (`0.0` = model default, or `0.40`–`0.99`) |
| `wake` | `custom_wake_threshold` | `0.2` | MultiNet7 threshold for Chinese pinyin wake phrases (`0.15`–`0.50`) |
| `wake` | `phrases` | `小智小智`, `你好小智` | Custom Chinese pinyin wake commands loaded into `mn7_cn` |
| `vad` | `mode` / `min_noise_ms` | `3` / `600` | VadNet1 aggressiveness (`0`–`4`) and silence debounce |
| `vad` | `energy_threshold_db` | `-42.0` | Minimum speech energy floor in dBFS to reject background noise |
| `vad` | `wake_guard_ms` / `min_speech_ms` | `450` / `280` | Post-wake cooldown and minimum continuous speech before recording locks |
| `vad` | `silence_timeout_ms` / `max_record_ms` | `1500` / `12000` | Pause tolerance before finalizing utterance, and max turn length |
| `chat` | `live_stt_enabled` / `live_stt_interval_ms` | `true` / `1200` | Enable real-time draft transcription bubble while speaking |
| `chat` | `direct_audio` | `false` | `true` sends WAV directly to multimodal Gemini (skips separate STT call) |
| `chat` | `llm_stream` / `llm_disable_thinking` | `true` / `true` | Enable SSE token streaming and disable Gemini hidden thinking latency |
| `ui` | `boot_text` / `stream_char_delay_ms` | `加载中……` / `35` | Boot splash text and typewriter interval per UTF-8 character (`0` = instant) |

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
- [x] **Phase 2 — Voice Chat & Minimalist UI**: Live STT draft bubbles, SSE streaming LLM, `settings.json` + `.env` workflow
- [ ] **Phase 3 — Voice Output (TTS)**: Wire MAX98357A (`GPIO 4/5/6`) and stream cloud TTS playback
- [ ] **Phase 4 — Phone Control**: BLE HID / Tasker & MacroDroid triggers for hands-free phone automation
