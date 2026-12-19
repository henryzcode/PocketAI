# PocketAI

[English](README.md) | **简体中文**

**PocketAI** 是一款基于 **ESP32-S3-N16R8** 打造的开源便携式随身 AI 语音助手固件。项目集成了本地离线神经网络语音唤醒（ESP-SR WakeNet9 + 中文 MultiNet7 + VadNet1）、抗噪实时语音转文字（Live STT）、流式 OpenAI 兼容大模型对话、基于 MAX98357A 功放的**本地离线中文 TTS 语音合成**（`esp_tts` 小乐音库）及云端 TTS 回退、播报中即时语音打断（Barge-In），以及运行在 1.54 寸 ST7789 IPS 屏幕上的 **20 fps 极简机器眼表情界面（RoboEyes UI）**。

---

## 核心特性

- **离线多唤醒词引擎（ESP-SR 2.6.2）**
  - 在 ESP32-S3 本地同时运行双 **WakeNet9** 模型（`你好小智`、`Hi, ESP`）与量化中文 **MultiNet7**（`小智小智` / `你好小智`）及 **VadNet1**，待机完全离线零流量。
  - 仓库已预打包 `models/srmodels.bin`，PlatformIO 烧录时自动写入 `0xC10000` 的 `model` 分区，无需繁琐配置 ESP-IDF menuconfig。
- **抗噪语音采集与实时转写（Live STT）**
  - **80 Hz 高通滤波** + 单级 **ESP-SR WebRTC 降噪** + **自适应环境底噪追踪**（`snr_margin_db`、`speech_drop_db`），嘈杂环境下也能灵敏拾音且不会卡死在聆听状态。
  - **边说边出字**：说话期间后台定时上传峰值归一化 16 kHz WAV 至 Whisper 兼容接口（如 Groq `whisper-large-v3-turbo`），底部字幕区实时刷新你说的话。
- **离线本地 TTS + 云端 TTS 与即时打断（Barge-In）**
  - **本地离线 ESP-TTS（默认 `tts.provider: "local"`）**：直接运行乐鑫官方端侧中文语音合成引擎（`esp_tts_chinese` + `0x610000` 分区内存映射的 `models/esp_tts_voice_data_xiaole.dat`），16 kHz 连续无停顿流畅播报，约 50 ms 起播，零云端额度消耗。
  - **云端 TTS（`"cloud"` / `"auto"`）**：支持 Gemini 原生 TTS（`gemini-2.5-flash-preview-tts`）与任意兼容 OpenAI `/v1/audio/speech` 的 PCM/WAV 接口，采用 PSRAM 全量缓冲杜绝弱网断续。
  - **音画同步与 `< 25 ms` 语音打断**：字幕与语音播报同步显现，且在播报或思考过程中随时喊唤醒词即可瞬间打断并进入新一轮聆听。
- **极简黑底白字机器眼动画界面（RoboEyes UI）**
  - 240×240 ST7789 屏幕基于 OPI PSRAM 双缓冲 `LGFX_Sprite` 以 **20 fps** 丝滑渲染，全程零闪烁。
  - 支持 8 种表情状态（`NEUTRAL` 待机、`LISTENING` 聆听、`THINKING` 思考、`SPEAKING` 播报、`HAPPY` 开心、`SAD` 难过、`ANGRY` 生气、`SLEEPY` 离线困倦），包含平滑缓动扫视、随机自然眨眼，以及底部精简居中双行字幕/状态栏（内置 `efontCN_16` 缺字过滤，彻底消除方框乱码）。
- **配置与密钥完全解耦**
  - 所有可微调参数集中在 [`settings.json`](settings.json)，编译前自动校验并内嵌进固件。
  - Wi-Fi 与 API 密钥保存在被 `.gitignore` 忽略的 `.env` 文件中（模板见 [`.env.example`](.env.example)），杜绝泄露风险。

---

## 系统架构

```mermaid
flowchart LR
    MIC["INMP441 I2S 麦克风\n16 kHz / 32-bit 单声道"] --> AI["AudioInput\n80 Hz 高通 + 增益位移\n(Core 0)"]
    AI --> AFE["ESP-SR AFE\nWebRTC 降噪 + VadNet1\nWakeNet9 (双模型)"]
    AFE --> DET["WakeEngine 检测\n中文 MultiNet7\n(Core 1)"]
    DET -->|唤醒 / 即时打断| FSM["主循环状态机\nIDLE / LISTENING / PROCESSING\n(Core 1)"]
    DET -->|降噪 16 kHz PCM + VAD| VC["VoiceChat\n自适应 VAD + PSRAM 缓存\n(Core 0 常驻任务)"]
    VC -->|16 kHz WAV| STT["云端 STT\n兼容 OpenAI Whisper"]
    VC -->|SSE 流式请求| LLM["云端大模型 LLM\n兼容 OpenAI 接口"]
    VC --> TTS["TtsEngine\n本地离线 ESP-TTS (小乐)\n或云端 TTS"]
    TTS -->|I2S TX| AMP["MAX98357A 功放\n3 W 扬声器"]
    TTS -->|同步字幕增量| FSM
    STT -->|实时草稿与终稿| FSM
    FSM --> UI["DisplayUI\n20 fps 机器眼动画 + 底部字幕\nPSRAM LGFX_Sprite ST7789"]
```

---

## 硬件配置与接线

### 硬件清单

| 模块 | 型号与规格 | 当前状态 |
| --- | --- | --- |
| 主控板 | ESP32-S3-N16R8-CAM（16 MB QIO Flash，8 MB OPI PSRAM） | 已接入 |
| 显示屏 | 1.54 寸 ST7789 IPS 屏幕（240×240，SPI 接口） | 已接入 |
| 麦克风 | INMP441 全向 I2S 数字麦克风 | 已接入 |
| 功放 | MAX98357A I2S 数字功放模块（3 W）+ 喇叭 | 已接入 |

### 已验证的 GPIO 引脚分配

所有硬件引脚均固定在 [`include/pins.h`](include/pins.h)。

#### ST7789 显示屏（`SPI2_HOST`）

| ST7789 引脚 | ESP32-S3 GPIO | 说明 |
| --- | --- | --- |
| `VCC` | `3V3` | 共用 3.3 V 电源 |
| `GND` | `GND` | 共地 |
| `SCL` | `GPIO 10` | SPI 时钟（40 MHz 写入） |
| `SDA` | `GPIO 9` | SPI MOSI |
| `RST` | `GPIO 14` | 屏幕复位 |
| `DC` | `GPIO 13` | 数据 / 命令选择 |
| `CS` | `GPIO 12` | 片选 |
| `BL` | `GPIO 11` | PWM 背光 |

#### INMP441 麦克风（`I2S_NUM_0` RX，`<driver/i2s_std.h>`）

| INMP441 引脚 | ESP32-S3 GPIO | 说明 |
| --- | --- | --- |
| `VDD` | `3V3` | 共用 3.3 V 电源 |
| `GND` | `GND` | 共地 |
| `L/R` | `GND` | 固定为左声道（`I2S_STD_SLOT_LEFT`） |
| `WS` | `GPIO 15` | 字选择时钟（LRCLK） |
| `SCK` | `GPIO 16` | 位时钟（BCLK） |
| `SD` | `GPIO 7` | 音频数据输出 → ESP32 DIN |

#### MAX98357A 功放（`I2S_NUM_1` TX，`<driver/i2s_std.h>`）

| MAX98357A 引脚 | ESP32-S3 GPIO | 说明 |
| --- | --- | --- |
| `VIN` | `5V` | 5 V 供电输入 |
| `GND` | `GND` | 共地 |
| `LRC` | `GPIO 4` | 左右声道时钟 |
| `BCLK` | `GPIO 5` | 位时钟 |
| `DIN` | `GPIO 6` | I2S 音频数据输入 |

---

## 目录结构

```text
PocketAI/
├── platformio.ini                       # ESP32-S3 QIO/OPI PSRAM、esp_sr_16.csv 分区与模型镜像配置
├── settings.json                        # 全部可微调参数（屏幕、音频、唤醒词、VAD、TTS、对话、网络）
├── .env.example                         # Wi-Fi 与 STT/LLM/TTS API 密钥配置模板
├── models/
│   ├── srmodels.bin                     # 预打包 WakeNet9 (双模型) + VadNet1 + MultiNet7 + FST (0xC10000)
│   └── esp_tts_voice_data_xiaole.dat    # 乐鑫官方离线中文小乐音库数据 (0x610000)
├── scripts/
│   ├── prebuild_config.py               # PlatformIO 预构建脚本：内嵌 settings.json 与解析 .env
│   └── pack_sr_models.py                # 从乐鑫官方仓库拉取模型并打包 models/srmodels.bin
├── include/
│   ├── pins.h                           # 固定 GPIO 引脚定义
│   ├── app_settings.h                   # settings.json 配置结构体
│   ├── audio_input.h                    # INMP441 I2S 采集驱动
│   ├── audio_output.h                   # MAX98357A I2S 播放驱动（软件音量、提示音、即时打断）
│   ├── wake_engine.h                    # 双 WakeNet9 + MultiNet7 + VadNet1 唤醒引擎
│   ├── tts_engine.h                     # 本地离线 ESP-TTS + 云端 TTS 统一引擎（含音画同步回调）
│   ├── voice_chat.h                     # 自适应 VAD 录音、实时 STT 与 SSE 流式大模型客户端
│   └── display_ui.h                     # 极简黑底白字 RoboEyes 机器眼表情与字幕界面
└── src/
    ├── main.cpp                         # 非阻塞主状态机（含即时打断与表情联动）
    ├── app_settings.cpp                 # cJSON 配置解析
    ├── audio_input.cpp                  # I2S RX + 80 Hz 高通滤波 + 增益限幅
    ├── audio_output.cpp                 # I2S TX DMA 动态采样率播放与快速中断
    ├── wake_engine.cpp                  # FreeRTOS 双核 AFE 采集与检测任务
    ├── tts_engine.cpp                   # 分区内存映射小乐离线 TTS 与 Gemini/OpenAI 云端 TTS
    ├── voice_chat.cpp                   # Core 0 常驻对话任务、PSRAM 音频缓冲、WAV 编码与 HTTP/SSE
    └── display_ui.cpp                   # 20 fps PSRAM LGFX_Sprite 机器眼动画渲染与双行字幕换行
```

---

## 快速开始

### 1. 环境准备

- [PlatformIO](https://platformio.org/)（VS Code 插件或 `pio` 命令行工具）
- Python 3
- ESP32-S3-N16R8 通过 USB 连接电脑（Linux 默认端口 `/dev/ttyACM0`）
- **2.4 GHz Wi-Fi 网络**（ESP32-S3 仅支持 2.4 GHz，不支持 5 GHz 频段）

### 2. 配置 `.env`

将模板复制为 `.env` 并填入你的 Wi-Fi 与 API 密钥（`.env` 已被 `.gitignore` 忽略，构建时自动生成忽略的 `include/secrets_gen.h`）：

```bash
cp .env.example .env
```

示例配置（**Groq** Whisper STT + **Google Gemini** OpenAI 兼容接口 + 默认**本地离线 TTS**）：

```env
WIFI_SSID=你的2.4G_WiFi名称
WIFI_PASSWORD=你的WiFi密码

STT_API_URL=https://api.groq.com/openai/v1/audio/transcriptions
STT_API_KEY=gsk_你的Groq密钥
STT_MODEL=whisper-large-v3-turbo

LLM_API_URL=https://generativelanguage.googleapis.com/v1beta/openai/chat/completions
LLM_API_KEY=AIza你的Gemini密钥
LLM_MODEL=gemini-2.5-flash
```

> 支持任意兼容 OpenAI `/v1/audio/transcriptions`、`/v1/chat/completions` 及可选 `/v1/audio/speech` 的服务（Groq、Gemini、OpenAI、硅基流动、DeepSeek、通义千问等）。

### 3. 编译、烧录与查看串口日志

首次部署需要同时刷入固件/语音唤醒模型以及本地离线 TTS 音库（`0x610000`）：

```bash
# 1. 编译并烧录固件、引导程序、分区表与唤醒模型 models/srmodels.bin (0xC10000)
pio run -t upload

# 2. 将离线中文 TTS 音库刷入 spiffs 分区 (0x610000，仅需烧录一次)
esptool --chip esp32s3 --port /dev/ttyACM0 --baud 921600 write-flash 0x610000 models/esp_tts_voice_data_xiaole.dat

# 3. 打开串口监视器
pio device monitor
```

> **提示**：首次写入 `0x610000`（离线音库）和 `0xC10000`（唤醒模型）后，日常只修改代码、`.env` 或 `settings.json` 时，仅需使用 `esptool` 刷写 `0x10000` 处的 `.pio/build/esp32-s3-devkitc-1/firmware.bin` 即可秒级更新。

---

## 参数微调说明（`settings.json`）

所有可调参数均集中于 [`settings.json`](settings.json)，修改后重新烧录即生效：

| 分组 | 参数 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `lcd` | `brightness` / `rotation` | `200` / `0` | 屏幕背光亮度（0–255）与旋转方向 |
| `audio` | `sample_rate` / `upload_sample_rate` | `16000` / `16000` | 本地采样率与上传 WAV 采样率 |
| `audio` | `mic_gain_shift` / `hpf_enabled` | `14` / `true` | INMP441 32→16 位右移（`14`=+12 dB）与 80 Hz 高通滤波 |
| `wake` | `wakenet_threshold` / `custom_wake_threshold` | `0.0` / `0.2` | WakeNet9 阈值（`0.0`=默认）与 MultiNet7 拼音灵敏度 |
| `wake` | `phrases` | `小智小智`、`你好小智` | MultiNet7 中文拼音唤醒词列表 |
| `vad` | `mode` / `min_noise_ms` | `3` / `200` | VadNet1 严格度（`0`–`4`）与静音防抖时长 |
| `vad` | `energy_threshold_db` / `snr_margin_db` / `speech_drop_db` | `-48.0` / `5.5` / `18.0` | 自适应环境底噪门限与说话结束回落判定 |
| `vad` | `silence_timeout_ms` / `max_record_ms` | `850` / `12000` | 句中停顿容忍时长与单次最长录音时长 |
| `tts` | `enabled` / `provider` | `true` / `"local"` | TTS 开关与模式：`"local"`（离线小乐）、`"cloud"` 或 `"auto"` |
| `tts` | `local_partition` / `local_speed` | `"spiffs"` / `3` | 离线音库所在分区与语速（`0`–`5`） |
| `tts` | `volume` / `wake_chime` / `speak_greeting` | `70` / `true` / `true` | 输出音量（`0`–`100`）、唤醒提示音与开机问候播报 |
| `chat` | `live_stt_enabled` / `live_stt_interval_ms` | `true` / `1600` | 说话期间是否启用实时字幕转写及刷新间隔 |
| `chat` | `direct_audio` / `llm_stream` | `false` / `true` | 可选 Gemini 单步直传音频；SSE 流式输出 |
| `ui` | `boot_text` / `stream_char_delay_ms` | `加载中……` / `20` | 开机提示文字与关闭 TTS 时的逐字显示间隔 |

---

## 自定义离线唤醒词

- **增删中文唤醒词**：直接修改 [`settings.json`](settings.json) 中的 `wake.phrases`（使用空格分隔的中文拼音，例如 `"xiao zhi tong xue"`）。
- **更换乐鑫官方 WakeNet9 模型**：运行打包脚本重新生成 `models/srmodels.bin`（例如切换为 `wn9_hilexin`、`wn9_xiaoaitongxue`）：

```bash
python3 scripts/pack_sr_models.py wn9_nihaoxiaozhi wn9_hiesp
```

脚本会自动从 `espressif/esp-sr` 拉取官方权重，连同 `vadnet1_medium`、`mn7_cn` 及极速开机 `fst` 一起打包，并校验总大小不超过 `esp_sr_16.csv` 的 3.875 MB `model` 分区上限。

---

## 开发路线图

- [x] **阶段 1 — 硬件调试与本地唤醒**：ST7789 + INMP441（`<driver/i2s_std.h>`）+ ESP-SR WakeNet9/MultiNet7/VadNet1
- [x] **阶段 2 — 抗噪语音对话体系**：自适应底噪 VAD、Live STT 实时字幕、SSE 流式大模型、`settings.json` + `.env` 解耦配置
- [x] **阶段 3 — 离线/云端 TTS 与机器眼 UI**：接入 MAX98357A（`GPIO 4/5/6`）、端侧离线中文 ESP-TTS + 云端回退、即时语音打断（Barge-In）与 20 fps RoboEyes 表情界面
- [ ] **阶段 4 — 手机联动控制**：接入 BLE HID 或 Tasker / MacroDroid 实现语音控制手机
