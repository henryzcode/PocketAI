# `settings.json` 参数详解与填写规范

`settings.json` 集中管理 PocketAI 的全部非敏感运行参数（屏幕、音频、本地离线唤醒、抗噪 VAD、本地/云端 TTS、对话模型、界面与网络）。

> **生效方式与校验机制**
> 1. 编译前由 `scripts/prebuild_config.py` 自动校验 JSON 语法，并压缩内嵌为 `include/embedded_settings.h`（因此任何格式错误会在编译阶段直接报错）。
> 2. 修改 `settings.json` 后需**重新编译并烧录固件**（仅更新 `0x10000` 的 `firmware.bin` 即可，无需重刷模型或音库分区）。
> 3. **JSON 语法规范**：必须使用双引号 `"`，不允许注释（`//` 或 `/* */`），不允许尾逗号（trailing comma）。
> 4. Wi-Fi 密码与各类 API Key 属于敏感信息，不写在 `settings.json` 中，请配置在项目根目录的 `.env`（参考 `.env.example`）。

---

## 1. `lcd` — ST7789 屏幕显示

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `brightness` | `int` | `200` | `0` ~ `255` | 屏幕 PWM 背光亮度（`GPIO 11`，44.1 kHz PWM）。`0` 为熄屏，`255` 为最亮；日常室内推荐 `160` ~ `220`，兼顾清晰度与功耗。 |
| `rotation` | `int` | `0` | `0`、`1`、`2`、`3` | 屏幕顺时针旋转方向：`0` = 0°、`1` = 90°、`2` = 180°、`3` = 270°。按外壳实际装配朝向填写。 |
| `sleep_timeout_ms` | `int` | `30000` | `0` 或 ≥ `1000`（ms） | 待机无交互后自动熄屏休眠的等待时长（默认 `30000` = 30 秒；填 **`0`** 禁用自动熄屏）。超时后会先渐变暗屏，随后关闭 ST7789 面板并让 Core 1 进入 `WAITI` 休眠，仅留 Core 0 持续监听离线唤醒词；唤醒后瞬间点亮屏幕。 |
| `fade_out_ms` | `int` | `800` | `0` ~ `5000`（ms） | 自动熄屏前背光平滑渐暗的过渡时长（采用二次感知曲线，视觉过渡柔和；填 `0` 为直接熄屏）。渐暗途中喊唤醒词会立即恢复亮度进入聆听。 |

---

## 2. `audio` — 麦克风采集与前级预处理

对应驱动：`src/audio_input.cpp` 与 `src/voice_chat.cpp`。

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `sample_rate` | `int` | `16000` | **必须填 `16000`** | I2S 麦克风本地采样率（Hz）。ESP-SR（WakeNet9 / MultiNet7 / VadNet1）与 WebRTC NS Pro 均严格要求 16 kHz 输入，**请勿修改**。 |
| `upload_sample_rate` | `int` | `16000` | `8000` 或 `16000` | 上传给云端 STT（Whisper 等）的 WAV 采样率（Hz）。`16000` 保留全频带语音识别率最高；若网络极慢可降为 `8000`（固件自动 2:1 下采样，体积减半）。 |
| `mic_gain_shift` | `int` | `14` | `11` ~ `16`（推荐 `13` ~ `15`） | INMP441 输出 32-bit 采样右移位数（将 24-bit 有效数据映射到 16-bit PCM）。**数值越小，麦克风增益越大**：每减 `1` 约增加 `+6 dB`（`16` = 0 dB，`15` = +6 dB，`14` = +12 dB，`13` = +18 dB）。过小会导致近距离说话破音削波，过大则拾音距离变短。 |
| `hpf_enabled` | `bool` | `true` | `true` / `false` | 是否开启一阶 80 Hz 高通滤波器。推荐保持 `true`，用于滤除直流偏置、50/60 Hz 工频嗡声和风噪，不影响人声清晰度。 |
| `ns_enabled` | `bool` | `false` | `true` / `false` | 是否在 `VoiceChat` 阶段额外启用第二级 WebRTC NS Pro 10 ms 降噪。因为 ESP-SR AFE 内部**已开启一级降噪**，推荐保持 `false` 以避免双重降噪导致声音发闷或丢尾音。 |
| `ns_mode` | `int` | `1` | `0`、`1`、`2` | 仅当 `ns_enabled: true` 时生效。`0` = 轻度降噪、`1` = 中度降噪、`2` = 强力降噪。 |

---

## 3. `wake` — 离线语音唤醒（WakeNet9 + MultiNet7）

对应模块：`src/wake_engine.cpp`。PocketAI 同时运行双 WakeNet9 模型（`你好小智`、`Hi, ESP`）和中文 MultiNet7 拼音命令词引擎。

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `model_partition` | `string` | `"model"` | 分区表中的分区名 | 存放 `srmodels.bin` 的 Flash 分区标签（对应 `esp_sr_16.csv` 中 `0xC10000` 的 `model` 分区），通常无需修改。 |
| `wakenet_mode` | `int` | `90` | `90` 或 `95` | WakeNet9 预置检测模式：`90`（`DET_MODE_90`，更灵敏，推荐日常便携使用）；`95`（`DET_MODE_95`，更严格，抗误唤醒更强，适合电视/音响旁）。 |
| `wakenet_threshold` | `float` | `0.0` | `0.0` 或 `0.40` ~ `0.99` | WakeNet9 置信度阈值覆写。填 **`0.0`** 表示使用模型自带出厂最优阈值（推荐）；填 `0.40`~`0.99` 时强制覆盖阈值（越低越灵敏，越高越严格）。 |
| `custom_wake_threshold` | `float` | `0.15` | `0.10` ~ `0.60` | 中文 MultiNet7 自定义拼音唤醒词检测阈值。**越低越灵敏**（默认 `0.15` 兼顾“小智小智/小智同学”高命中率）；若嘈杂环境频繁误唤醒，可上调至 `0.20` ~ `0.30`。 |
| `custom_wake_duration_ms` | `int` | `6000` | `2000` ~ `10000`（ms） | MultiNet7 单次识别窗口最大时长。搭配固件静音段自动清窗逻辑，`6000` ms 可避免说话刚好跨过超时边界被截断。 |
| `phrases` | `array<object>` | 6 条（见下） | 数组元素含 `id`、`pinyin`、`display` | MultiNet7 自定义中文唤醒词列表。 |

### `wake.phrases` 填写规范

每个数组对象包含三个字段：

```json
{ "id": 3, "pinyin": "xiao zhi tong xue", "display": "小智同学" }
```

- `id`（`int`，必填，从 `1` 开始连续正整数）：MultiNet7 内部命令编号，**不可重复且必须 > 0**。
- `pinyin`（`string`，必填）：**全小写、不带声调、音节之间用单个英文空格分隔**的标准汉语拼音（例如 `"xiao zhi tong xue"`）。
  - 禁止包含标点、汉字、声调数字或连续空格，否则 ESP-SR FST 编译会报错并忽略该条。
  - 可为同一唤醒词添加平翘舌/方言容错别名（例如 `"xiao zi xiao zi"` 映射到 `"小智小智"`），大幅提升口语识别率。
- `display`（`string`，选填）：触发后在串口日志中显示的中文名称；留空时默认回退为 `pinyin`。

---

## 4. `vad` — 抗噪人声检测与录音断句

对应模块：`src/wake_engine.cpp`（VadNet1）与 `src/voice_chat.cpp`（三阶段自适应底噪录音状态机：唤醒保护 → 等待起声 → 持续录音与停顿截断）。

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `mode` | `int` | `3` | `0` ~ `4` | ESP-SR VadNet1 严格等级：`0` 最宽松（弱声也算人声），`4` 最严格（强抗背景噪声）。推荐 `3`。 |
| `min_noise_ms` | `int` | `200` | `100` ~ `500`（ms） | VadNet1 判定从“人声”恢复到“静音”所需的最小连续噪声时长，用于平滑短促停顿。 |
| `vadnet_threshold` | `float` | `0.0` | `0.0` 或 `0.50` ~ `0.99` | VadNet1 神经网络概率阈值覆写。`0.0` 表示沿用 `mode` 对应的默认阈值；填 `0.50`~`0.99` 时自定义覆盖（越高越难触发）。 |
| `energy_threshold_db` | `float` | `-48.0` | `-60.0` ~ `-30.0`（dBFS） | 绝对声压能量底线。环境越安静可设越低（如 `-52.0` 提升远场灵敏度）；环境嘈杂可提高至 `-42.0` ~ `-38.0` 抑制底噪误触发。 |
| `snr_margin_db` | `float` | `5.5` | `3.0` ~ `12.0`（dB） | 动态信噪比门限：实际起声门限 = `max(energy_threshold_db, 实时底噪 + snr_margin_db)`。背景声大时自动抬高门限，防止把空调/风扇声当成说话。 |
| `speech_drop_db` | `float` | `18.0` | `10.0` ~ `25.0`（dB） | 说话结束回落判定：录音超过 400 ms 后，若当前音量比本次人声峰值低超过该值，则认为已停止近场说话，防止远处的电视/谈话声把录音拖死。 |
| `wake_guard_ms` | `int` | `120` | `50` ~ `300`（ms） | 唤醒后屏蔽期，过滤唤醒词本身的尾音以及提示音残响，避免把“小智小智”录入用户问题中。 |
| `pre_roll_ms` | `int` | `350` | `150` ~ `600`（ms） | 预录环形缓冲时长。确认起声后会把前 `pre_roll_ms` 音频补回句首，彻底避免吞掉第一两个字。 |
| `min_speech_ms` | `int` | `120` | `80` ~ `300`（ms） | 确认“用户开始说话”所需的累计前景人声时长，用于过滤敲击、咳嗽等瞬时脉冲杂音。 |
| `min_continue_speech_ms` | `int` | `64` | `32` ~ `160`（ms） | 句中超过 160 ms 短停顿后，需持续达到该时长的人声才刷新最后说话时间戳，防止偶发杂音无限续命录音。 |
| `silence_timeout_ms` | `int` | `850` | `500` ~ `1800`（ms） | 说完一句话后的静音断句等待时长。设短响应更快，设长（如 `1100`）适合思考停顿较多的长句。 |
| `no_speech_timeout_ms` | `int` | `5000` | `2000` ~ `10000`（ms） | 唤醒后如果一直未检测到有效人声，超时自动退回 `IDLE` 待机。 |
| `min_record_ms` | `int` | `280` | `200` ~ `600`（ms） | 有效语音的最短总时长，短于该值视为无效误触发并直接返回待机。 |
| `max_record_ms` | `int` | `12000` | `5000` ~ `20000`（ms） | 单次最长录音上限（同时决定 PSRAM 录音缓冲区大小：16 kHz × 2 B × 秒数；12 秒约占 384 KB PSRAM）。 |

---

## 5. `tts` — 语音合成、全局语速与音画同步

对应模块：`src/tts_engine.cpp` 与 `src/audio_output.cpp`。

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `enabled` | `bool` | `true` | `true` / `false` | 语音播报总开关。设为 `false` 时不初始化功放，仅通过屏幕流式字幕回复。 |
| `provider` | `string` | `"volcengine"` | `"local"` / `"volcengine"` / `"google"` / `"openai"` / `"cloud"` / `"auto"` | TTS 引擎选择：<br>• `"volcengine"`：优先使用火山引擎豆包语音合成（自动兼容 V3 单向流式与 V1 经典接口），未填凭证/断网/失败时自动回退本地离线 ESP-TTS<br>• `"local"`：纯本地离线 ESP-TTS（小乐音库，零延迟、免流量）<br>• `"google"` / `"openai"`：指定使用 Google Gemini 或 OpenAI 兼容云端 TTS（失败自动回退本地）<br>• `"auto"`：按“火山 → Gemini/OpenAI → 本地”顺序自动选择已配置的通道<br>• `"cloud"`：仅云端，不回退本地。<br>注：错误语音报错始终优先走本地离线 ESP-TTS。 |
| `local_partition` | `string` | `"spiffs"` | 分区表中的分区名 | 存放 `esp_tts_voice_data_xiaole.dat`（`0x610000`）的 Flash 分区名。 |
| `local_speed` | `int` | `3` | `0` ~ `5`（整数） | 本地 ESP-TTS 基准语速档位（`0` 最慢，`5` 最快，`3` 为实测自然基准）。当 `speech_speed == 1.0` 时直接使用该档位。 |
| `speech_speed` | `float` | `1.0` | `0.5` ~ `2.0`（浮点倍率） | **全局语速倍率**（越大越快，超限会被固件自动钳位到 `0.5`~`2.0`）：<br>• 本地 ESP-TTS：基于 `local_speed` 按音节耗时表自动映射至最接近的原生变速档位（变速不变调）<br>• OpenAI TTS：直接作为请求体 `"speed"` 参数发送<br>• Gemini TTS：自动追加对应语速提示词。 |
| `text_sync_speed` | `float` | `1.0` | `0.5` ~ `2.5`（浮点倍率） | **文字同步生成速度倍率**（超限自动钳位到 `0.5`~`2.5`）：<br>• `1.0`：与扬声器实际发声进度 1:1 精准同步<br>• `> 1.0`（如 `1.2`）：字幕比人声稍快，方便提前扫读<br>• `< 1.0`（如 `0.85`）：出字更舒缓，播报结束自动补齐末尾字符<br>• 关闭 TTS 时的纯文本流式输出也会按此倍率反向缩放 `ui.stream_char_delay_ms`。 |
| `volume` | `int` | `70` | `0` ~ `100` | 软件输出音量百分比。若使用 4Ω 3W 喇叭且 USB 供电电流偏小，建议控制在 `60` ~ `80` 避免功放峰值拉低供电导致重启。 |
| `sample_rate` | `int` | `24000` | `8000` ~ `48000`（Hz） | MAX98357A 默认初始化采样率（本地小乐播放时会自动切换为 `16000` Hz，云端音频会按返回的 WAV/MIME 采样率动态切换）。 |
| `model` | `string` | `"gemini-2.5-flash-preview-tts"` | 云端 TTS 模型名 | 云端 TTS 默认模型名（若 `.env` 中配置了 `TTS_MODEL` 则以 `.env` 优先）。 |
| `voice` | `string` | `"Kore"` | 云端音色名 | 云端 TTS 默认音色（若 `.env` 中配置了 `TTS_VOICE` 则以 `.env` 优先；OpenAI 常用 `alloy`/`nova`，Gemini 常用 `Kore`/`Puck` 等）。 |
| `style_prompt` | `string` | `"用自然友好、语速适中的语调朗读："` | 中文或英文指令 | 仅 Gemini TTS 使用的朗读风格前缀提示词。 |
| `wake_chime` | `bool` | `true` | `true` / `false` | 唤醒成功后是否播放双音阶“叮咚”提示音（880 Hz → 1175 Hz）。 |
| `speak_greeting` | `bool` | `true` | `true` / `false` | 开机联网就绪后是否自动语音朗读 `chat.greeting` 欢迎语（异常断网/缺配置时不论此项都会播报离线错误提示）。 |

---

## 6. `chat` — 语音识别与大模型对话

对应模块：`src/voice_chat.cpp`。

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `llm_provider` | `string` | `"auto"` | `"auto"` / `"volcengine"` / `"google"` / `"openai"` | 大模型 API 通道选择：<br>• `"auto"`：若 `.env` 已填 `VOLC_LLM_API_KEY` + `VOLC_LLM_MODEL` 则自动走火山方舟，否则走 `LLM_*`（Google Gemini / OpenAI）<br>• `"volcengine"`：强制使用火山方舟通道（`VOLC_LLM_*`）<br>• `"google"` / `"openai"`：强制使用 `LLM_*` 通道（即使 `.env` 里也存了火山密钥）。 |
| `stt_provider` | `string` | `"auto"` | `"auto"` / `"volcengine"` / `"groq"` / `"openai"` | 语音识别 API 通道选择：<br>• `"auto"`：若 `.env` 已填 `VOLC_APP_ID` + `VOLC_ACCESS_TOKEN` 则自动走火山豆包极速版 Flash ASR，否则走 `STT_*`（Groq / OpenAI Whisper）<br>• `"volcengine"`：强制使用火山语音识别通道<br>• `"groq"` / `"openai"`：强制使用 `STT_*` 通道（遇到 429 时若另一通道已配凭证还可自动跨通道兜底）。 |
| `assistant_name` | `string` | `"小智"` | 任意 UTF-8 字符串 | 助手名称标识。 |
| `greeting` | `string` | `"你好！我是小智，你的AI助手"` | 建议 ≤ 24 字 | 开机欢迎语，用于屏幕字幕与开机 TTS 播报。 |
| `system_prompt` | `string` | `"你是小智，用户的随身AI助手..."` | 任意 UTF-8 字符串 | 发送给大模型的系统角色设定。建议保留“控制在 60 字以内、不用 Markdown 和表情符号”的约束，既符合便携语音交互习惯，也避免屏幕字幕过长或本地 TTS 读出符号。 |
| `max_history_turns` | `int` | `6` | `0` ~ `12` | 上下文多轮记忆保留轮数（1 轮 = 1 问 + 1 答）。`0` 为单轮无记忆；过大将增加请求体积与延迟。 |
| `max_ui_messages` | `int` | `12` | 保留兼容字段 | 旧版聊天记录列表界面的最大条数配置，当前 RoboEyes 单屏双行字幕界面不使用此字段，保留以兼容旧配置。 |
| `stt_language` | `string` | `"zh"` | ISO-639-1 语言码（如 `"zh"`、`"en"`）或 `""` | 传给 Whisper 兼容 STT 接口的语言提示。中文场景明确填 `"zh"` 可显著提升识别准确率并减少误识别为英文/粤语。 |
| `stt_429_fallback` | `bool` | `true` | `true` / `false` | 开启后，当主云端 STT 返回 `HTTP 429`（请求频率/额度超限）时自动无缝兜底：**当轮立即切换**至局域网本地 STT（若 `.env` 已配 `LOCAL_STT_API_URL`）或 **Direct Audio** 直传多模态大模型（如 Gemini），并自动暂停 `live_stt` 防止继续消耗请求次数。 |
| `stt_fallback_cooldown_ms` | `int` | `600000` | `0` 或正整数（ms） | 触发 429 兜底后的冷却时间（默认 `600000` = 10 分钟）。冷却期内持续使用兜底通道且暂停 `live_stt`，到期后自动重新尝试主 STT；填 `0` 表示直至重启前一直保持兜底。 |
| `live_stt_enabled` | `bool` | `true` | `true` / `false` | 是否开启“边说边出字”实时转写（后台定时把已录制音频片段发给 STT，底部字幕实时更新）。网络较慢或省额度时可设为 `false`。 |
| `live_stt_interval_ms` | `int` | `1600` | `800` ~ `3000`（ms） | `live_stt_enabled: true` 时两次实时转写的最小请求间隔，越大越省 STT 额度与带宽。 |
| `direct_audio` | `bool` | `false` | `true` / `false` | 是否跳过独立 STT、直接将 WAV 音频内联发给支持音频输入的多模态模型（如 Gemini）。普通纯文本 LLM 必须保持 `false`。 |
| `llm_stream` | `bool` | `true` | `true` / `false` | 是否启用大模型 SSE 流式接收。保持 `true` 可显著缩短首字与首音延迟。 |
| `llm_disable_thinking` | `bool` | `true` | `true` / `false` | 对 Gemini 2.5 等带思考链的 OpenAI 兼容接口发送 `reasoning_effort: "none"` 关闭深度思考，大幅降低语音对话等待时间。 |

---

## 7. `ui` — 界面文案与流式节奏

对应模块：`src/main.cpp` 与 `src/display_ui.cpp`。

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `boot_text` | `string` | `"加载中……"` | 建议 ≤ 10 字 | 上电初始化期间显示在屏幕底部的加载文案。 |
| `stream_char_delay_ms` | `int` | `20` | `0` ~ `100`（ms/字） | **未开启 TTS 语音同步时**的纯文本打字机逐字延迟（开启 TTS 播报时由语音进度 + `tts.text_sync_speed` 实时驱动，不额外延迟）。 |

---

## 8. `network` — Wi-Fi 与 HTTP 超时

对应模块：`src/voice_chat.cpp` 与 `src/tts_engine.cpp`。

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `wifi_timeout_ms` | `int` | `8000` | `3000` ~ `20000`（ms） | 开机等待连接 2.4 GHz Wi-Fi 的最长阻塞时间。超时后进入离线待机（并语音提示断网），Wi-Fi 仍在后台自动重连。 |
| `http_timeout_ms` | `int` | `20000` | `8000` ~ `45000`（ms） | STT / LLM / 云端 TTS 单次 HTTP(S) 请求超时时间。若使用境外接口延迟偏高，可适当调大至 `25000` ~ `30000`。 |

---

## 9. `phone` — 语音控制手机（iPhone BLE 键鼠 + Android 无线 ADB）

对应模块：`src/phone_controller.cpp`、`src/ble_hid_controller.cpp`、`src/adb_client.cpp`。

| 字段名 | 类型 | 默认值 | 取值范围 / 规范 | 用处与说明 |
| --- | --- | --- | --- | --- |
| `enabled` | `bool` | `true` | `true` / `false` | 手机语音控制总开关。关闭时不广播 BLE、不注入控制提示词。 |
| `default_target` | `string` | `"auto"` | `"auto"` / `"iphone"` / `"android"` | 默认控制目标：<br>• `"auto"`：若 iPhone 蓝牙已连接则控制 iPhone，否则若已配置 `ANDROID_ADB_HOST` 则控制 Android<br>• `"iphone"` / `"android"`：固定目标（也可随时语音说“切换控制安卓/苹果”动态切换）。 |
| `ble_enabled` | `bool` | `true` | `true` / `false` | 是否开启 BLE HID 复合键鼠（键盘 + 鼠标 + 媒体键），供 iPhone 蓝牙配对控制。 |
| `ble_name` | `string` | `"PocketAI"` | ≤ 16 字节 ASCII | iPhone 蓝牙搜索列表中显示的设备名称。 |
| `adb_enabled` | `bool` | `true` | `true` / `false` | 是否开启 Android 局域网无线 ADB 客户端（手机 IP 填在 `.env` 的 `ANDROID_ADB_HOST`）。 |
| `adb_port` | `int` | `5555` | `1` ~ `65535` | Android 无线 ADB 默认端口（`adb tcpip 5555`；可由 `.env` 中 `ANDROID_ADB_PORT` 覆盖）。 |
| `adb_timeout_ms` | `int` | `4000` | `1000` ~ `20000`（ms） | Android ADB 连接与单条命令执行超时时间。 |

---

## 常见场景快速调优建议

| 使用场景 | 建议调整项 |
| --- | --- |
| **想让小智说话更快、字幕略微超前** | `tts.speech_speed: 1.2`，`tts.text_sync_speed: 1.15` |
| **客厅/电视旁防误唤醒与防录音卡死** | `wake.wakenet_mode: 95`，`wake.custom_wake_threshold: 0.25`，`vad.energy_threshold_db: -42.0`，`vad.snr_margin_db: 7.0` |
| **安静书房提升远场拾音距离** | `audio.mic_gain_shift: 13`，`vad.energy_threshold_db: -52.0`，`wake.custom_wake_threshold: 0.14` |
| **说话停顿较多，容易被提前截断** | `vad.silence_timeout_ms: 1100`，`vad.max_record_ms: 15000` |
| **切换云端高自然度 TTS（断网自动保底）** | `tts.provider: "auto"`，并在 `.env` 中配置 `TTS_API_URL` / `TTS_API_KEY` / `TTS_MODEL` / `TTS_VOICE` |
