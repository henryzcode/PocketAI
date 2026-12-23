# PocketLink v1 Protocol Specification

PocketLink v1 is the lightweight, zero-BLE LAN/Hotspot WebSocket protocol connecting **PocketAI (ESP32-S3)** to **PocketApp-android** and **PocketApp-ios**.

When a phone connects over PocketLink:
- The phone offloads **cloud networking, STT, LLM, persistent conversation memory, tool calling (phone control), and TTS**.
- The ESP32-S3 acts as a low-latency wireless voice & RoboEyes face terminal (wake word, mic AFE/VAD, speaker I2S playback, ST7789 animations & synced subtitles).
- When the phone disconnects, ESP32-S3 seamlessly falls back to its built-in standalone cloud mode with zero reboot.

---

## 1. Zero-Config Discovery

ESP32-S3 advertises itself on the connected Wi-Fi or Phone Personal Hotspot via **two mechanisms simultaneously**:

1. **mDNS (`_pocketai._tcp`)**
   - Hostname: `pocketai.local` (configurable via `companion.mdns_name`)
   - Service: `_pocketai._tcp`, TCP port `8765` (configurable via `companion.ws_port`)
   - TXT records: `proto=1`, `sr=16000`, `name=PocketAI`

2. **UDP Discovery Beacon (port `8766`)**
   - Every `2000 ms` while no phone is connected, ESP32-S3 sends a UTF-8 JSON UDP datagram to:
     - `255.255.255.255:8766` (LAN broadcast)
     - `<WiFi.gatewayIP()>:8766` (direct unicast to the Phone's Personal Hotspot IP — works even when mobile hotspots drop multicast/broadcast packets!)
   - Payload:
     ```json
     {
       "type": "pocketai_beacon",
       "proto": 1,
       "name": "PocketAI",
       "ip": "10.236.227.244",
       "ws_port": 8765,
       "sample_rate": 16000
     }
     ```

3. **WebSocket Endpoint**
   - Phone App connects to `ws://<esp32_ip>:<ws_port>/ws` (RFC 6455).

---

## 2. Frame Formats

### 2.1 Text Frames (`opcode = 0x01`)
UTF-8 JSON objects with a required `"type"` string field.

### 2.2 Binary Frames (`opcode = 0x02`)
Raw 16-bit signed little-endian mono PCM audio prefixed by a **4-byte header**:

| Offset | Size | Field | Description |
| --- | --- | --- | --- |
| `0` | 1 byte | `stream_type` | `0x01` = Mic uplink (ESP32 → Phone); `0x02` = TTS downlink (Phone → ESP32) |
| `1` | 1 byte | `flags` | `0x00` = normal audio chunk; `0x01` = final chunk |
| `2` | 2 bytes | `seq` | `uint16_t` little-endian sequence number |
| `4` | N bytes | `pcm16` | Signed 16-bit LE mono PCM samples (recommended `1024–4096` bytes per frame) |

---

## 3. Control Messages

### 3.1 Phone → ESP32

| `type` | Fields | Behavior on ESP32 |
| --- | --- | --- |
| `hello` | `app` (string), `proto` (int), `device` (string) | Completes handshake; ESP32 replies `hello_ack` and enters Companion Mode. |
| `ping` | `ts` (int64) | ESP32 replies `{"type":"pong","ts":<ts>}`. |
| `state` | `face` (`neutral`/`listening`/`thinking`/`speaking`/`happy`/`sad`/`angry`/`sleepy`), `status` (string) | Updates RoboEyes expression and header status pill. |
| `subtitle` | `text` (string), `clear` (bool, optional) | Sets or clears full subtitle text. |
| `tool_status` | `tool` (string), `status` (`running`/`done`/`error`), `summary` (string) | Shows tool execution feedback on status bar + thinking face. |
| `tts_start` | `sample_rate` (int, default `16000`), `text` (string, optional) | Wakes screen, configures I2S speaker sample rate, starts speaking face & subtitle stream. |
| `text_delta` | `text` (string) | Appends incremental text to subtitle stream in sync with incoming PCM audio. |
| `tts_end` | `face` (string, optional, default `happy`), `status` (string, optional) | Marks end of TTS stream; ESP32 finishes draining PCM buffer and returns to idle (holding subtitle for 3 s). |
| `tts_cancel` | — | Immediately stops speaker output and clears PCM buffer. |
| `error` | `message` (string), `speak` (bool, optional) | Displays error subtitle with sad face (and optional local offline alert). |

### 3.2 ESP32 → Phone

| `type` | Fields | Meaning |
| --- | --- | --- |
| `hello_ack` | `device`, `proto`, `sample_rate`, `tts_sample_rate`, `int_heap` | Confirms PocketLink v1 session is active. |
| `pong` | `ts` | Keepalive response. |
| `wake` | `word`, `source`, `confidence` | Wake word triggered (`小智小智` / `你好小智` / `小智同学` / `Hi,ESP`). |
| `audio_start` | `sample_rate` (`16000`), `channels` (`1`), `bits` (`16`) | Mic streaming started; `0x01` binary frames follow. |
| `audio_end` | `duration_ms`, `reason` (`vad_silence`/`max_len`) | User finished speaking; phone runs STT → LLM (+ tools) → TTS. |
| `audio_cancel` | `reason` (`no_speech`/`too_short`) | Recording discarded (silence/noise only); phone resets turn. |
| `barge_in` | `word` | User interrupted during processing/TTS; phone aborts current LLM/TTS immediately. |

---

## 4. Lightweight Hardware-Accelerated Encrypted `.env` Sync (`env-enc-v1`)

To synchronize `.env` secrets bidirectionally between Phone App and ESP32-S3 with **zero persistent RAM overhead** and **< 0.2 ms CPU time**, PocketLink uses ESP32-S3 silicon-accelerated **SHA-256 + AES-256-GCM** (no RSA/ECDH/TLS handshake bloat):

1. **Key Derivation (64-round hardware SHA-256)**:
   - `mac` = lowercase ESP32 Wi-Fi MAC returned in `hello_ack` (e.g. `d8:85:ac:d6:f9:1c`).
   - `salt` = 16 random bytes generated per message.
   - `key = SHA256("PocketLink-ENV-v1:" || UTF8(pair_pin) || ":" || UTF8(mac) || ":" || salt)`
   - Repeat 63 times: `key = SHA256(key || salt)` → 32-byte AES-256 key.
2. **AEAD Cipher (`AES-256-GCM`)**:
   - `iv` = 12 random bytes per message.
   - `aad` = ASCII `"pocketlink-env-v1"` (17 bytes).
   - `data` = `Base64(ciphertext || 16-byte GCM auth tag)`.
3. **Messages**:
   - **Phone → ESP32 (`env_push`)**: `{"type":"env_push","alg":"aes-256-gcm","salt":"...","iv":"...","data":"..."}` → ESP32 verifies GCM tag, writes keys to NVS (`pocket_env`), hot-reloads `RuntimeSecrets`, replies `{"type":"env_push_ack","ok":true,"updated":N,"message":"..."}`.
   - **Phone → ESP32 (`env_pull`)**: Phone sends encrypted challenge `{"op":"pull","ts":...}` using the same scheme; ESP32 verifies PIN first, then encrypts its active `.env` with a fresh `salt` & `iv` and replies `{"type":"env_pull_resp","ok":true,"alg":"aes-256-gcm","salt":"...","iv":"...","data":"..."}`.
