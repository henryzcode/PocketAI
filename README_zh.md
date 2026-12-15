# PocketAI

[English](README.md) | **简体中文**

**PocketAI** 是一款基于 **ESP32-S3-N16R8** 打造的开源便携式随身 AI 语音助手固件。项目集成了本地离线神经网络语音唤醒（ESP-SR WakeNet9 + 中文 MultiNet7 + VadNet1）、说话期间实时语音转文字（Live STT）、流式 OpenAI 兼容大模型对话（SSE 逐字输出），以及运行在 1.54 寸 ST7789 IPS 屏幕上的极简黑底白字 WhatsApp 风格聊天界面。

---

## 核心特性

- **离线多唤醒词引擎（ESP-SR 2.6.2）**
  - 在 ESP32-S3 本地同时运行双 **WakeNet9** 模型（`你好小智`、`Hi, ESP`）与量化中文 **MultiNet7**（`小智小智` / `你好小智`）及 **VadNet1**，待机完全离线零流量。
  - 仓库已预打包 `models/srmodels.bin`，PlatformIO 烧录时自动写入 `0xC10000` 的 `model` 分区，无需繁琐配置 ESP-IDF menuconfig。
- **自然的语音对话体验**
  - **唤醒尾音防抢答保护**（`wake_guard_ms`）：过滤唤醒词自身尾音，听到用户真正开口提问才开始录制。
  - **容忍句中停顿与断句**：结合 `VadNet1` 能量门限与静音超时（默认容忍约 2 秒句中思考/换气停顿），避免抢答截断。
  - **边说边出字（Live STT）**：说话期间后台定时截取 8 kHz 降采样 WAV 发给兼容 OpenAI Whisper 的 STT 接口（如 Groq `whisper-large-v3-turbo`），右侧用户气泡实时原地更新你说的话，说完可直接复用结果。
  - **SSE 流式逐字回复**：支持 HTTP/1.1 Chunked SSE（`stream: true`），大模型吐字即刻逐字符渲染在左侧小智气泡中（兼容 Gemini、Groq、OpenAI、DeepSeek、通义千问等 OpenAI 协议接口，也支持 Gemini 单步直传音频模式）。
- **极简黑底白字聊天界面**
  - 纯黑背景、白色 `efontCN_16` 中文/ASCII 自动换行、左右聊天气泡与自动滚动，采用 OPI PSRAM 双缓冲 `LGFX_Sprite` 渲染，全程零闪烁。
- **配置与密钥完全解耦**
  - 所有可微调参数集中在 [`settings.json`](settings.json)，编译前自动校验并内嵌进固件。
  - Wi-Fi 与 API 密钥保存在被 `.gitignore` 忽略的 `.env` 文件中（模板见 [`.env.example`](.env.example)），杜绝泄露风险。

---

## 系统架构

```mermaid
flowchart LR
    MIC["INMP441 I2S 麦克风\n16 kHz / 32-bit 单声道"] --> AI["AudioInput\n去直流 + 增益位移\n(Core 0)"]
    AI --> AFE["ESP-SR AFE\nWebRTC 降噪 + VadNet1\nWakeNet9 (双模型)"]
    AFE --> DET["WakeEngine 检测\n中文 MultiNet7\n(Core 1)"]
    DET -->|唤醒事件| FSM["主循环状态机\nIDLE / LISTENING / PROCESSING"]
    DET -->|降噪 16 kHz PCM + VAD| VC["VoiceChat\nPSRAM 环形预录与缓存"]
    VC -->|8 kHz WAV 快照| STT["云端 STT\n兼容 OpenAI Whisper"]
    STT -->|实时草稿与终稿| FSM
    VC -->|SSE 流式请求| LLM["云端大模型 LLM\n兼容 OpenAI 接口"]
    LLM -->|逐 Token 增量| FSM
    FSM --> UI["DisplayUI\nPSRAM LGFX_Sprite\nST7789 240x240 SPI"]
```

---

## 硬件配置与接线

### 硬件清单

| 模块 | 型号与规格 | 当前状态 |
| --- | --- | --- |
| 主控板 | ESP32-S3-N16R8-CAM（16 MB QIO Flash，8 MB OPI PSRAM） | 已接入 |
| 显示屏 | 1.54 寸 ST7789 IPS 屏幕（240×240，SPI 接口） | 已接入 |
| 麦克风 | INMP441 全向 I2S 数字麦克风 | 已接入 |
| 功放 | MAX98357A I2S 数字功放模块（3 W） | 引脚已预留（阶段 3 TTS） |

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

#### MAX98357A 功放（预留，待接入）

| MAX98357A 引脚 | ESP32-S3 GPIO | 说明 |
| --- | --- | --- |
| `VIN` | `5V` | 供电输入 |
| `LRC` | `GPIO 4` | 预留 |
| `BCLK` | `GPIO 5` | 预留 |
| `DIN` | `GPIO 6` | 预留 |

---

## 目录结构

```text
PocketAI/
├── platformio.ini             # ESP32-S3 QIO/OPI PSRAM、esp_sr_16.csv 分区与模型镜像配置
├── settings.json              # 全部可微调参数（屏幕、音频、唤醒词、VAD、对话、网络）
├── .env.example               # Wi-Fi 与 STT/LLM API 密钥配置模板
├── models/
│   └── srmodels.bin           # 预打包 WakeNet9 (双模型) + VadNet1 + 中文 MultiNet7 + FST
├── scripts/
│   ├── prebuild_config.py     # PlatformIO 预构建脚本：内嵌 settings.json 与解析 .env
│   └── pack_sr_models.py      # 从乐鑫官方仓库拉取模型并打包 models/srmodels.bin
├── include/
│   ├── pins.h                 # 固定 GPIO 引脚定义
│   ├── app_settings.h         # settings.json 配置结构体
│   ├── audio_input.h          # INMP441 I2S 采集驱动
│   ├── wake_engine.h          # 双 WakeNet9 + MultiNet7 + VadNet1 唤醒引擎
│   ├── voice_chat.h           # VAD 录音、实时 STT 与 SSE 流式大模型客户端
│   └── display_ui.h           # 极简黑底白字 WhatsApp 风格界面
└── src/
    ├── main.cpp               # 非阻塞主状态机
    ├── app_settings.cpp       # cJSON 配置解析
    ├── audio_input.cpp        # I2S 标准模式采样 + 去直流滤波 + 增益限幅
    ├── wake_engine.cpp        # FreeRTOS 双核 AFE 采集与检测任务
    ├── voice_chat.cpp         # PSRAM 音频缓冲、8 kHz WAV 编码、HTTP/SSE 客户端
    └── display_ui.cpp         # PSRAM LGFX_Sprite 渲染、UTF-8 换行与逐字打字机效果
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

示例配置（**Groq** Whisper STT + **Google Gemini** OpenAI 兼容接口）：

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

> 支持任意兼容 OpenAI `/v1/audio/transcriptions` 与 `/v1/chat/completions` 的服务（Groq、Gemini、OpenAI、硅基流动、DeepSeek、通义千问等）。

### 3. 编译、烧录与查看串口日志

```bash
pio run -t upload && pio device monitor
```

PlatformIO 会自动完成：
1. 执行 `scripts/prebuild_config.py` 校验 `settings.json` 并解析 `.env`。
2. 依次刷入 `bootloader.bin`、`esp_sr_16.csv` 分区表、`firmware.bin`（`0x10000`）与 `models/srmodels.bin`（`0xC10000`）。

> **提示**：首次完整烧录写入模型分区后，如果后续只修改代码、`.env` 或 `settings.json`，可使用 `esptool` 仅刷入 `0x10000` 处的 `firmware.bin` 以加快调试速度。

---

## 参数微调说明（`settings.json`）

所有可调参数均集中于 [`settings.json`](settings.json)，修改后重新烧录即生效：

| 分组 | 参数 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `lcd` | `brightness` / `rotation` | `200` / `0` | 屏幕背光亮度（0–255）与旋转方向 |
| `audio` | `sample_rate` / `upload_sample_rate` | `16000` / `8000` | 本地采样率与上传 WAV 采样率（8 kHz 可将上传体积减半） |
| `audio` | `mic_gain_shift` | `14` | INMP441 32→16 位右移位数（`16`=0 dB、`15`=+6 dB、`14`=+12 dB） |
| `wake` | `wakenet_threshold` | `0.0` | WakeNet9 阈值（`0.0` 使用模型默认，或设为 `0.40`–`0.99`） |
| `wake` | `custom_wake_threshold` | `0.2` | MultiNet7 中文自定义唤醒词灵敏度（`0.15`–`0.50`，越小越灵敏） |
| `wake` | `phrases` | `小智小智`、`你好小智` | MultiNet7 中文拼音唤醒词列表 |
| `vad` | `mode` / `min_noise_ms` | `3` / `600` | VadNet1 严格度（`0`–`4`）与静音防抖时长 |
| `vad` | `energy_threshold_db` | `-42.0` | 语音能量底噪过滤门限（dBFS） |
| `vad` | `wake_guard_ms` / `min_speech_ms` | `450` / `280` | 唤醒后防抢答冷却时长与确认开口的最短持续说话时长 |
| `vad` | `silence_timeout_ms` / `max_record_ms` | `1500` / `12000` | 句中停顿容忍时长与单次最长录音时长 |
| `chat` | `live_stt_enabled` / `live_stt_interval_ms` | `true` / `1200` | 说话期间是否启用实时转写气泡及刷新间隔 |
| `chat` | `direct_audio` | `false` | `true` 时直接将 WAV 传给多模态 Gemini（跳过单独 STT） |
| `chat` | `llm_stream` / `llm_disable_thinking` | `true` / `true` | 开启 SSE 流式输出，以及关闭 Gemini 隐藏思考耗时 |
| `ui` | `boot_text` / `stream_char_delay_ms` | `加载中……` / `35` | 开机提示文字与逐字打字机间隔（毫秒，`0` 为整块立即显示） |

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
- [x] **阶段 2 — 实时语音对话与极简聊天界面**：Live STT 实时上屏、SSE 流式大模型、`settings.json` + `.env` 配置体系
- [ ] **阶段 3 — 语音播报（TTS）**：接入预留引脚的 MAX98357A（`GPIO 4/5/6`）实现云端流式语音播放
- [ ] **阶段 4 — 手机联动控制**：接入 BLE HID 或 Tasker / MacroDroid 实现语音控制手机
