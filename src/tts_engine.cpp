#include "tts_engine.h"
#include "runtime_secrets.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_tts_voice_template.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

namespace {

constexpr size_t MAX_TTS_SAMPLES  = 24000 * 45;
constexpr size_t IO_CHUNK_BYTES   = 4096;
constexpr size_t LOCAL_VOICE_MAP  = 0x2E0000;  // ~2.94 MB covers xiaole.dat (2,938,039 B)

bool isNonEmpty(const char *s) {
    return s != nullptr && s[0] != '\0';
}

bool isHttps(const char *url) {
    return url != nullptr && strncmp(url, "https://", 8) == 0;
}

bool strContains(const char *haystack, const char *needle) {
    return haystack != nullptr && needle != nullptr && strstr(haystack, needle) != nullptr;
}

int8_t b64DecodeChar(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return static_cast<int8_t>(c - 'A');
    if (c >= 'a' && c <= 'z') return static_cast<int8_t>(c - 'a' + 26);
    if (c >= '0' && c <= '9') return static_cast<int8_t>(c - '0' + 52);
    if (c == '+') return 62;
    if (c == '/') return 63;
    if (c == '=') return -2;
    return -1;
}

class PsramPcmBuffer {
  public:
    explicit PsramPcmBuffer(size_t initialSamples = 24000 * 10) {
        cap_ = initialSamples;
        buf_ = static_cast<int16_t *>(
            heap_caps_malloc(cap_ * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (buf_ == nullptr) {
            cap_ = 0;
        }
    }

    ~PsramPcmBuffer() {
        if (buf_ != nullptr) {
            heap_caps_free(buf_);
            buf_ = nullptr;
        }
    }

    bool ready() const { return buf_ != nullptr; }
    const int16_t *data() const { return buf_; }
    size_t samples() const { return count_; }
    void clear() {
        count_ = 0;
        hasLo_ = false;
    }

    void pushSamples(const int16_t *pcm, size_t n) {
        if (buf_ == nullptr || pcm == nullptr || n == 0) {
            return;
        }
        while (count_ + n > cap_) {
            if (!grow()) {
                n = (cap_ > count_) ? (cap_ - count_) : 0;
                break;
            }
        }
        if (n > 0) {
            memcpy(buf_ + count_, pcm, n * sizeof(int16_t));
            count_ += n;
        }
    }

    void pushBytes(const uint8_t *data, size_t len) {
        if (buf_ == nullptr || len == 0) {
            return;
        }
        for (size_t i = 0; i < len; ++i) {
            if (!hasLo_) {
                loByte_ = data[i];
                hasLo_ = true;
            } else {
                uint16_t u = static_cast<uint16_t>(loByte_) | (static_cast<uint16_t>(data[i]) << 8);
                hasLo_ = false;
                if (count_ >= cap_) {
                    if (!grow()) {
                        return;
                    }
                }
                buf_[count_++] = static_cast<int16_t>(u);
            }
        }
    }

  private:
    bool grow() {
        if (cap_ >= MAX_TTS_SAMPLES) {
            return false;
        }
        size_t nextCap = cap_ + 24000 * 6;
        if (nextCap > MAX_TTS_SAMPLES) {
            nextCap = MAX_TTS_SAMPLES;
        }
        int16_t *nextBuf = static_cast<int16_t *>(
            heap_caps_realloc(buf_, nextCap * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (nextBuf == nullptr) {
            return false;
        }
        buf_ = nextBuf;
        cap_ = nextCap;
        return true;
    }

    int16_t *buf_ = nullptr;
    size_t cap_ = 0;
    size_t count_ = 0;
    uint8_t loByte_ = 0;
    bool hasLo_ = false;
};

template <typename ByteCallback>
bool readHttpBodyStream(NetworkClient &stream, bool isChunked, int contentLen,
                        uint32_t timeoutMs, volatile bool &stopFlag, ByteCallback onBytes) {
    uint8_t *ioBuf = static_cast<uint8_t *>(
        heap_caps_malloc(IO_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (ioBuf == nullptr) {
        return false;
    }

    const uint32_t deadline = millis() + timeoutMs;

    if (!isChunked) {
        int remaining = contentLen;
        while (millis() < deadline && (remaining != 0) && !stopFlag) {
            int avail = stream.available();
            if (avail > 0) {
                size_t toRead = static_cast<size_t>(avail);
                if (toRead > IO_CHUNK_BYTES) toRead = IO_CHUNK_BYTES;
                if (remaining > 0 && static_cast<int>(toRead) > remaining) {
                    toRead = static_cast<size_t>(remaining);
                }
                int n = stream.read(ioBuf, toRead);
                if (n > 0) {
                    onBytes(ioBuf, static_cast<size_t>(n));
                    if (remaining > 0) remaining -= n;
                }
            } else {
                if (!stream.connected()) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        }
        heap_caps_free(ioBuf);
        return !stopFlag;
    }

    while (millis() < deadline && !stopFlag) {
        std::string sizeLine;
        while (millis() < deadline && !stopFlag) {
            if (stream.available() > 0) {
                int ch = stream.read();
                if (ch < 0) continue;
                if (ch == '\n') break;
                if (ch != '\r') sizeLine.push_back(static_cast<char>(ch));
            } else {
                if (!stream.connected()) {
                    heap_caps_free(ioBuf);
                    return !stopFlag;
                }
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        }
        if (stopFlag) break;

        size_t start = 0;
        while (start < sizeLine.size() && (sizeLine[start] == ' ' || sizeLine[start] == '\t')) ++start;
        sizeLine = sizeLine.substr(start);
        if (sizeLine.empty()) continue;

        size_t semi = sizeLine.find(';');
        if (semi != std::string::npos) sizeLine.resize(semi);
        size_t chunkLen = strtoul(sizeLine.c_str(), nullptr, 16);
        if (chunkLen == 0) {
            heap_caps_free(ioBuf);
            return !stopFlag;
        }

        size_t remaining = chunkLen;
        while (remaining > 0 && millis() < deadline && !stopFlag) {
            int avail = stream.available();
            if (avail > 0) {
                size_t toRead = remaining < IO_CHUNK_BYTES ? remaining : IO_CHUNK_BYTES;
                if (static_cast<size_t>(avail) < toRead) toRead = static_cast<size_t>(avail);
                int n = stream.read(ioBuf, toRead);
                if (n > 0) {
                    remaining -= static_cast<size_t>(n);
                    onBytes(ioBuf, static_cast<size_t>(n));
                }
            } else {
                if (!stream.connected()) {
                    heap_caps_free(ioBuf);
                    return !stopFlag;
                }
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        }

        uint8_t crlf = 0;
        while (crlf < 2 && millis() < deadline && !stopFlag) {
            if (stream.available() > 0) {
                int ch = stream.read();
                if (ch == '\n') break;
                ++crlf;
            } else {
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        }
    }

    heap_caps_free(ioBuf);
    return !stopFlag;
}

class GeminiAudioJsonParser {
  public:
    GeminiAudioJsonParser(PsramPcmBuffer &pcm, uint32_t defaultRate)
        : pcm_(pcm), sampleRate_(defaultRate) {}

    void feed(const uint8_t *data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            processChar(static_cast<char>(data[i]));
        }
    }

    void finish() {
        flushB64();
    }

    uint32_t sampleRate() const { return sampleRate_; }

  private:
    enum class State : uint8_t {
        SCAN,
        WAIT_MIME_COLON,
        WAIT_MIME_QUOTE,
        IN_MIME,
        WAIT_DATA_COLON,
        WAIT_DATA_QUOTE,
        IN_DATA,
    };

    void flushB64() {
        if (b64Len_ < 2) {
            b64Len_ = 0;
            return;
        }
        uint8_t out3[3];
        int8_t v0 = b64Quad_[0];
        int8_t v1 = b64Quad_[1];
        int8_t v2 = (b64Len_ > 2) ? b64Quad_[2] : -2;
        int8_t v3 = (b64Len_ > 3) ? b64Quad_[3] : -2;
        if (v0 >= 0 && v1 >= 0) {
            out3[0] = static_cast<uint8_t>((v0 << 2) | (v1 >> 4));
            size_t outN = 1;
            if (v2 >= 0) {
                out3[1] = static_cast<uint8_t>(((v1 & 0x0F) << 4) | (v2 >> 2));
                outN = 2;
                if (v3 >= 0) {
                    out3[2] = static_cast<uint8_t>(((v2 & 0x03) << 6) | v3);
                    outN = 3;
                }
            }
            pcm_.pushBytes(out3, outN);
        }
        b64Len_ = 0;
    }

    void parseMimeRate() {
        const size_t pos = mimeBuf_.find("rate=");
        if (pos != std::string::npos) {
            uint32_t rate = static_cast<uint32_t>(strtoul(mimeBuf_.c_str() + pos + 5, nullptr, 10));
            if (rate >= 8000 && rate <= 48000) {
                sampleRate_ = rate;
            }
        }
    }

    void processChar(char c) {
        switch (state_) {
            case State::SCAN:
                recent_.push_back(c);
                if (recent_.size() > 16) {
                    recent_.erase(0, recent_.size() - 16);
                }
                if (recent_.size() >= 10 && recent_.compare(recent_.size() - 10, 10, "\"mimeType\"") == 0) {
                    mimeBuf_.clear();
                    state_ = State::WAIT_MIME_COLON;
                } else if (recent_.size() >= 6 && recent_.compare(recent_.size() - 6, 6, "\"data\"") == 0) {
                    b64Len_ = 0;
                    state_ = State::WAIT_DATA_COLON;
                }
                break;

            case State::WAIT_MIME_COLON:
                if (c == ':') state_ = State::WAIT_MIME_QUOTE;
                else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') state_ = State::SCAN;
                break;

            case State::WAIT_MIME_QUOTE:
                if (c == '"') state_ = State::IN_MIME;
                else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') state_ = State::SCAN;
                break;

            case State::IN_MIME:
                if (c == '"') {
                    parseMimeRate();
                    state_ = State::SCAN;
                    recent_.clear();
                } else if (mimeBuf_.size() < 64) {
                    mimeBuf_.push_back(c);
                }
                break;

            case State::WAIT_DATA_COLON:
                if (c == ':') state_ = State::WAIT_DATA_QUOTE;
                else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') state_ = State::SCAN;
                break;

            case State::WAIT_DATA_QUOTE:
                if (c == '"') state_ = State::IN_DATA;
                else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') state_ = State::SCAN;
                break;

            case State::IN_DATA:
                if (c == '"') {
                    flushB64();
                    state_ = State::SCAN;
                    recent_.clear();
                    break;
                }
                int8_t v = b64DecodeChar(static_cast<unsigned char>(c));
                if (v == -1) {
                    break;
                }
                b64Quad_[b64Len_++] = v;
                if (b64Len_ == 4) {
                    flushB64();
                }
                break;
        }
    }

    PsramPcmBuffer &pcm_;
    uint32_t sampleRate_ = 24000;
    State state_ = State::SCAN;
    std::string recent_;
    std::string mimeBuf_;
    int8_t b64Quad_[4] = {0};
    uint8_t b64Len_ = 0;
};

std::string generateUuidV4() {
    const uint32_t r0 = esp_random();
    const uint32_t r1 = esp_random();
    const uint32_t r2 = esp_random();
    const uint32_t r3 = esp_random();
    char buf[40];
    snprintf(buf, sizeof(buf), "%08lx-%04lx-4%03lx-%04lx-%04lx%08lx",
             static_cast<unsigned long>(r0),
             static_cast<unsigned long>((r1 >> 16) & 0xFFFF),
             static_cast<unsigned long>(r1 & 0x0FFF),
             static_cast<unsigned long>(0x8000 | ((r2 >> 16) & 0x3FFF)),
             static_cast<unsigned long>(r2 & 0xFFFF),
             static_cast<unsigned long>(r3));
    return std::string(buf);
}

// Streaming base64 PCM extractor for Volcengine OpenSpeech TTS (supports both V3 NDJSON & V1 JSON)
class VolcAudioJsonParser {
  public:
    explicit VolcAudioJsonParser(PsramPcmBuffer &pcm) : pcm_(pcm) {}

    void feed(const uint8_t *data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            processChar(static_cast<char>(data[i]));
        }
    }

    void finish() { flushB64(); }
    const std::string &diag() const { return diagBuf_; }

  private:
    enum class State : uint8_t {
        SCAN,
        WAIT_DATA_COLON,
        WAIT_DATA_VALUE,
        IN_DATA,
    };

    void flushB64() {
        if (b64Len_ < 2) {
            b64Len_ = 0;
            return;
        }
        uint8_t out3[3];
        const int8_t v0 = b64Quad_[0];
        const int8_t v1 = b64Quad_[1];
        const int8_t v2 = (b64Len_ > 2) ? b64Quad_[2] : -2;
        const int8_t v3 = (b64Len_ > 3) ? b64Quad_[3] : -2;
        if (v0 >= 0 && v1 >= 0) {
            out3[0] = static_cast<uint8_t>((v0 << 2) | (v1 >> 4));
            size_t outN = 1;
            if (v2 >= 0) {
                out3[1] = static_cast<uint8_t>(((v1 & 0x0F) << 4) | (v2 >> 2));
                outN = 2;
                if (v3 >= 0) {
                    out3[2] = static_cast<uint8_t>(((v2 & 0x03) << 6) | v3);
                    outN = 3;
                }
            }
            pcm_.pushBytes(out3, outN);
        }
        b64Len_ = 0;
    }

    void appendDiag(char c) {
        if (diagBuf_.size() < 320 && c != '\r') {
            diagBuf_.push_back(c);
        }
    }

    void processChar(char c) {
        switch (state_) {
            case State::SCAN:
                appendDiag(c);
                recent_.push_back(c);
                if (recent_.size() > 8) {
                    recent_.erase(0, recent_.size() - 8);
                }
                if (recent_.size() >= 6 && recent_.compare(recent_.size() - 6, 6, "\"data\"") == 0) {
                    state_ = State::WAIT_DATA_COLON;
                }
                break;

            case State::WAIT_DATA_COLON:
                appendDiag(c);
                if (c == ':') {
                    state_ = State::WAIT_DATA_VALUE;
                } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                    state_ = State::SCAN;
                }
                break;

            case State::WAIT_DATA_VALUE:
                if (c == '"') {
                    b64Len_ = 0;
                    state_ = State::IN_DATA;
                } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                    appendDiag(c);
                    state_ = State::SCAN;
                }
                break;

            case State::IN_DATA:
                if (c == '"') {
                    flushB64();
                    state_ = State::SCAN;
                } else {
                    const int8_t val = b64DecodeChar(static_cast<unsigned char>(c));
                    if (val == -2) {
                        flushB64();
                    } else if (val >= 0) {
                        b64Quad_[b64Len_++] = val;
                        if (b64Len_ == 4) {
                            flushB64();
                        }
                    }
                }
                break;
        }
    }

    PsramPcmBuffer &pcm_;
    State state_ = State::SCAN;
    std::string recent_;
    std::string diagBuf_;
    int8_t b64Quad_[4] = {0, 0, 0, 0};
    uint8_t b64Len_ = 0;
};

void replaceAll(std::string &s, const char *from, const char *to) {
    const size_t flen = strlen(from);
    const size_t tlen = strlen(to);
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, flen, to);
        pos += tlen;
    }
}

size_t utf8CharLen(unsigned char c) {
    if ((c & 0x80) == 0x00) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

uint32_t decodeUtf8Cp(const std::string &s, size_t pos, size_t len) {
    const unsigned char c0 = static_cast<unsigned char>(s[pos]);
    if (len == 1) return c0;
    if (len == 2) return ((c0 & 0x1F) << 6) | (static_cast<unsigned char>(s[pos + 1]) & 0x3F);
    if (len == 3) {
        return ((c0 & 0x0F) << 12) |
               ((static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[pos + 2]) & 0x3F);
    }
    if (len == 4) {
        return ((c0 & 0x07) << 18) |
               ((static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 12) |
               ((static_cast<unsigned char>(s[pos + 2]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[pos + 3]) & 0x3F);
    }
    return 0;
}

uint32_t estimateCharWeight(const std::string &s, size_t pos, size_t len, uint32_t cp) {
    if (cp == 'A' && pos + 1 < s.size() && s[pos + 1] == 'I') return 20;
    if (cp == 'I' && pos > 0 && s[pos - 1] == 'A') return 20;
    if (cp == 0x2103) return 30;  // ℃ -> 摄氏度
    if (cp == '%') return 30;     // % -> 百分之
    if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r') return 2;
    if (cp == 0xFF0C || cp == 0x3001 || cp == ',' || cp == 0xFF1B || cp == ';' ||
        cp == 0xFF1A || cp == ':') {
        return 14;  // Pause punctuation
    }
    if (cp == 0x3002 || cp == 0xFF01 || cp == 0xFF1F || cp == '.' || cp == '!' ||
        cp == '?' || cp == 0x2026) {
        return 18;  // Sentence-ending punctuation
    }
    if (cp >= 0x4E00 && cp <= 0x9FFF) return 10;  // CJK syllable
    if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
        return 8;
    }
    return (len > 1) ? 8 : 4;
}

// Calibrated against Xiaole 16 kHz output (speed 3 measured 25.8-26.4 ms/weight)
constexpr uint32_t kLocalTenthMsPerWeight[6] = {380, 330, 290, 260, 220, 190};

unsigned int resolveLocalSpeed(int baseSpeed, float speechSpeed) {
    const int clampedBase = (baseSpeed < 0) ? 0 : (baseSpeed > 5 ? 5 : baseSpeed);
    if (speechSpeed < 0.5f) speechSpeed = 0.5f;
    if (speechSpeed > 2.0f) speechSpeed = 2.0f;
    if (speechSpeed > 0.99f && speechSpeed < 1.01f) {
        return static_cast<unsigned int>(clampedBase);
    }
    const float targetTenthMs =
        static_cast<float>(kLocalTenthMsPerWeight[clampedBase]) / speechSpeed;
    unsigned int bestIdx = static_cast<unsigned int>(clampedBase);
    float bestDiff = 1e9f;
    for (unsigned int i = 0; i < 6; ++i) {
        float diff = static_cast<float>(kLocalTenthMsPerWeight[i]) - targetTenthMs;
        if (diff < 0.0f) diff = -diff;
        if (diff < bestDiff) {
            bestDiff = diff;
            bestIdx = i;
        }
    }
    return bestIdx;
}

// Emits UTF-8 characters strictly synchronized 1:1 with real audible I2S playback progress
class SyncTextEmitter {
  public:
    SyncTextEmitter(const std::string &text, uint32_t sampleRate,
                    TtsTextDeltaCallback cb, void *ctx, float textSyncSpeed = 1.0f)
        : text_(text),
          cb_(cb),
          ctx_(ctx),
          sampleRate_(sampleRate > 0 ? sampleRate : 16000),
          textSyncSpeed_(textSyncSpeed < 0.5f ? 0.5f : (textSyncSpeed > 2.5f ? 2.5f : textSyncSpeed)) {
        size_t pos = 0;
        uint32_t acc = 0;
        while (pos < text_.size()) {
            size_t len = utf8CharLen(static_cast<unsigned char>(text_[pos]));
            if (pos + len > text_.size()) len = text_.size() - pos;
            const uint32_t cp = decodeUtf8Cp(text_, pos, len);
            const uint32_t w = estimateCharWeight(text_, pos, len, cp);
            charStartsWeight_.push_back(acc);
            acc += w;
            pos += len;
            charEnds_.push_back(pos);
        }
        totalWeight_ = (acc > 0) ? acc : 1;
    }

    static void onProgress(size_t audibleSamples, size_t totalSamples, void *ctx) {
        static_cast<SyncTextEmitter *>(ctx)->updateByRatio(audibleSamples, totalSamples);
    }

    // Maps real audible audio progress [0..totalSamples] onto syllable-weighted char positions
    void updateByRatio(size_t audibleSamples, size_t totalSamples) {
        if (cb_ == nullptr || charEnds_.empty() || totalSamples == 0) {
            return;
        }
        const uint64_t curWeight = static_cast<uint64_t>(
            (static_cast<double>(audibleSamples) * static_cast<double>(totalWeight_) * textSyncSpeed_) /
            static_cast<double>(totalSamples));
        // Slight +5 (~0.5 char) lead so each character renders right as its syllable starts
        const uint64_t leadWeight = curWeight + 5;
        size_t target = emittedChars_;
        while (target < charEnds_.size() && charStartsWeight_[target] <= leadWeight) {
            ++target;
        }
        if (target == 0) {
            target = 1;
        }
        emitUpTo(target);
    }

    // Maps real-time audible local ESP-TTS samples using hardware-calibrated ms-per-weight table
    void updateByAudibleSamples(size_t audibleSamples, unsigned int speed) {
        if (cb_ == nullptr || charEnds_.empty()) {
            return;
        }
        const unsigned int idx = (speed > 5) ? 5 : speed;
        const uint64_t audibleTenthMs = (static_cast<uint64_t>(audibleSamples) * 10000ULL) / sampleRate_;
        const uint64_t curWeight = static_cast<uint64_t>(
            (static_cast<double>(audibleTenthMs) * textSyncSpeed_) / kLocalTenthMsPerWeight[idx]);
        const uint64_t leadWeight = curWeight + 5;
        size_t target = emittedChars_;
        while (target < charEnds_.size() && charStartsWeight_[target] <= leadWeight) {
            ++target;
        }
        if (target == 0) {
            target = 1;
        }
        emitUpTo(target);
    }

    void flushRemaining() {
        if (cb_ != nullptr && !charEnds_.empty()) {
            emitUpTo(charEnds_.size());
        }
    }

  private:
    void emitUpTo(size_t targetCharCount) {
        if (targetCharCount <= emittedChars_) {
            return;
        }
        const size_t startByte = (emittedChars_ == 0) ? 0 : charEnds_[emittedChars_ - 1];
        const size_t endByte = charEnds_[targetCharCount - 1];
        emittedChars_ = targetCharCount;
        if (endByte > startByte) {
            cb_(text_.substr(startByte, endByte - startByte), ctx_);
        }
    }

    const std::string &text_;
    TtsTextDeltaCallback cb_ = nullptr;
    void *ctx_ = nullptr;
    uint32_t sampleRate_ = 16000;
    float textSyncSpeed_ = 1.0f;
    std::vector<size_t> charEnds_;
    std::vector<uint32_t> charStartsWeight_;
    uint32_t totalWeight_ = 1;
    size_t emittedChars_ = 0;
};

}  // namespace

bool TtsEngine::begin(AudioOutput &audioOut, const AppSettings &settings) {
    audioOut_ = &audioOut;
    settings_ = settings;

    if (!settings_.ttsEnabled || !audioOut_->isReady()) {
        Serial.println("[TTS] Disabled or audio output not ready");
        return true;
    }

    // Always initialize local offline ESP-TTS so error alerts and offline fallback work in every mode
    initLocalTts();

    const char *cloudName = "OFF";
    if (isVolcConfigured() && (settings_.ttsProvider == "volcengine" || settings_.ttsProvider == "auto" ||
                               settings_.ttsProvider == "cloud")) {
        cloudName = "Volcengine";
    } else if (isCloudConfigured()) {
        cloudName = useGeminiProvider() ? "Gemini" : "OpenAI";
    }

    const unsigned int effLocalSpeed =
        resolveLocalSpeed(settings_.ttsLocalSpeed, settings_.ttsSpeechSpeed);
    Serial.printf("[TTS] Ready | mode=%s | local=%s | cloud=%s | speed=%.2fx(L%u) | sync=%.2fx\n",
                  settings_.ttsProvider.c_str(),
                  isLocalReady() ? "ON" : "OFF",
                  cloudName,
                  settings_.ttsSpeechSpeed,
                  effLocalSpeed,
                  settings_.ttsTextSyncSpeed);
    return true;
}

void TtsEngine::end() {
    if (localTts_ != nullptr) {
        esp_tts_destroy(localTts_);
        localTts_ = nullptr;
    }
    if (localVoice_ != nullptr) {
        esp_tts_voice_set_free(localVoice_);
        localVoice_ = nullptr;
    }
    if (mappedVoiceData_ != nullptr) {
        esp_partition_munmap(mmapHandle_);
        mappedVoiceData_ = nullptr;
        mmapHandle_ = 0;
    }
    if (psramVoiceData_ != nullptr) {
        heap_caps_free(psramVoiceData_);
        psramVoiceData_ = nullptr;
    }
}

bool TtsEngine::initLocalTts() {
    if (localTts_ != nullptr) {
        return true;
    }

    const char *label = settings_.ttsLocalPartition.empty() ? "spiffs" : settings_.ttsLocalPartition.c_str();
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
    if (part == nullptr) {
        Serial.printf("[TTS] Local voice partition '%s' not found\n", label);
        return false;
    }

    const size_t mapSize = (part->size < LOCAL_VOICE_MAP) ? part->size : LOCAL_VOICE_MAP;
    void *voicePtr = nullptr;

    esp_err_t err = esp_partition_mmap(part, 0, mapSize, ESP_PARTITION_MMAP_DATA, &mappedVoiceData_, &mmapHandle_);
    if (err == ESP_OK && mappedVoiceData_ != nullptr) {
        voicePtr = const_cast<void *>(mappedVoiceData_);
    } else {
        Serial.printf("[TTS] mmap failed (err=0x%x), loading voice data into PSRAM...\n", err);
        psramVoiceData_ = heap_caps_malloc(mapSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (psramVoiceData_ == nullptr) {
            Serial.println("[TTS] Failed to allocate PSRAM for local voice data");
            return false;
        }
        if (esp_partition_read(part, 0, psramVoiceData_, mapSize) != ESP_OK) {
            heap_caps_free(psramVoiceData_);
            psramVoiceData_ = nullptr;
            return false;
        }
        voicePtr = psramVoiceData_;
    }

    // Verify valid xiaole voice header (prevents crashing on erased 0xFF flash)
    if (memcmp(voicePtr, "xiaole", 6) != 0) {
        Serial.printf("[TTS] Partition '%s' (0x%lx) does not contain xiaole voice data\n",
                      label, static_cast<unsigned long>(part->address));
        end();
        return false;
    }

    localVoice_ = esp_tts_voice_set_init(&esp_tts_voice_template, voicePtr);
    if (localVoice_ == nullptr) {
        Serial.println("[TTS] esp_tts_voice_set_init failed");
        end();
        return false;
    }

    localTts_ = esp_tts_create(localVoice_);
    if (localTts_ == nullptr) {
        Serial.println("[TTS] esp_tts_create failed");
        end();
        return false;
    }

    localSampleRate_ = (localVoice_->sample_rate >= 8000 && localVoice_->sample_rate <= 48000)
                           ? static_cast<uint32_t>(localVoice_->sample_rate)
                           : 16000;
    Serial.printf("[TTS] Local ESP-TTS ready | voice=%s | fmt=%s | %lu Hz | speed=%d\n",
                  localVoice_->voice_name ? localVoice_->voice_name : "xiaole",
                  localVoice_->format ? localVoice_->format : "amrwb",
                  static_cast<unsigned long>(localSampleRate_),
                  settings_.ttsLocalSpeed);
    return true;
}

bool TtsEngine::isVolcConfigured() const {
    const char *appId = isNonEmpty(SECRET_VOLC_TTS_APP_ID) ? SECRET_VOLC_TTS_APP_ID : SECRET_VOLC_APP_ID;
    const char *token =
        isNonEmpty(SECRET_VOLC_TTS_ACCESS_TOKEN) ? SECRET_VOLC_TTS_ACCESS_TOKEN : SECRET_VOLC_ACCESS_TOKEN;
    return isNonEmpty(appId) && isNonEmpty(token) && isNonEmpty(SECRET_VOLC_TTS_API_URL);
}

bool TtsEngine::useGeminiProvider() const {
    if (isNonEmpty(SECRET_TTS_API_URL)) {
        return strContains(SECRET_TTS_API_URL, "generativelanguage.googleapis.com");
    }
    return strContains(SECRET_LLM_API_URL, "generativelanguage.googleapis.com");
}

bool TtsEngine::isCloudConfigured() const {
    if (isVolcConfigured()) {
        return true;
    }
    if (isNonEmpty(SECRET_TTS_API_KEY)) {
        return true;
    }
    if (useGeminiProvider() && isNonEmpty(SECRET_LLM_API_KEY)) {
        return true;
    }
    return false;
}

bool TtsEngine::isConfigured() const {
    if (!settings_.ttsEnabled || audioOut_ == nullptr || !audioOut_->isReady()) {
        return false;
    }
    if (settings_.ttsProvider == "local") {
        return isLocalReady();
    }
    if (settings_.ttsProvider == "cloud") {
        return isCloudConfigured();
    }
    return isLocalReady() || isCloudConfigured();
}

void TtsEngine::requestStop() {
    stopRequested_ = true;
    if (audioOut_ != nullptr) {
        audioOut_->requestStop();
    }
}

void TtsEngine::clearStop() {
    stopRequested_ = false;
    if (audioOut_ != nullptr) {
        audioOut_->clearStop();
    }
}

std::string TtsEngine::prepareLocalChineseText(const std::string &in) {
    std::string s = in;
    replaceAll(s, "API Key", "接口密钥");
    replaceAll(s, "API", "接口");
    replaceAll(s, "STT", "语音识别");
    replaceAll(s, "LLM", "大模型");
    replaceAll(s, "INMP441", "麦克风模块");
    replaceAll(s, "PSRAM", "内存");
    replaceAll(s, "AI", "人工智能");
    replaceAll(s, "Wi-Fi", "无线网");
    replaceAll(s, "WiFi", "无线网");
    replaceAll(s, ".env", "配置文件");
    replaceAll(s, "HTTP", "");
    replaceAll(s, "℃", "摄氏度");
    replaceAll(s, "°C", "摄氏度");
    replaceAll(s, "%", "百分之");
    replaceAll(s, "+", "加");
    replaceAll(s, "=", "等于");
    replaceAll(s, "(", "，");
    replaceAll(s, ")", "");
    replaceAll(s, "*", "");
    replaceAll(s, "#", "");
    replaceAll(s, "`", "");
    replaceAll(s, "\n", "，");
    replaceAll(s, "\r", "");
    return s;
}

bool TtsEngine::speakLocalAlert(const std::string &text,
                                TtsTextDeltaCallback deltaCb, void *deltaCtx) {
    if (text.empty() || !settings_.ttsEnabled || audioOut_ == nullptr || !audioOut_->isReady() ||
        stopRequested_) {
        return false;
    }
    audioOut_->clearStop();
    std::string err;
    if (isLocalReady()) {
        return speakLocal(text, err, deltaCb, deltaCtx);
    }
    if (isConfigured()) {
        return speak(text, err, deltaCb, deltaCtx);
    }
    return false;
}

bool TtsEngine::speak(const std::string &text, std::string &outErr,
                      TtsTextDeltaCallback deltaCb, void *deltaCtx) {
    if (text.empty() || !isConfigured() || stopRequested_) {
        return false;
    }
    if (audioOut_ != nullptr) {
        audioOut_->clearStop();
    }

    if (settings_.ttsProvider == "local") {
        return speakLocal(text, outErr, deltaCb, deltaCtx);
    }

    if (settings_.ttsProvider == "volcengine") {
        if (isVolcConfigured() && WiFi.status() == WL_CONNECTED) {
            if (speakVolcengine(text, outErr, deltaCb, deltaCtx) || stopRequested_) {
                return !stopRequested_;
            }
            Serial.printf("[TTS] Volcengine failed (%s), falling back to local ESP-TTS\n", outErr.c_str());
        }
        return speakLocal(text, outErr, deltaCb, deltaCtx);
    }

    if (settings_.ttsProvider == "google" || settings_.ttsProvider == "gemini") {
        if ((isNonEmpty(SECRET_TTS_API_KEY) || isNonEmpty(SECRET_LLM_API_KEY)) &&
            WiFi.status() == WL_CONNECTED) {
            if (speakGemini(text, outErr, deltaCb, deltaCtx) || stopRequested_) {
                return !stopRequested_;
            }
            Serial.printf("[TTS] Gemini failed (%s), falling back to local ESP-TTS\n", outErr.c_str());
        }
        return speakLocal(text, outErr, deltaCb, deltaCtx);
    }

    if (settings_.ttsProvider == "openai") {
        if (isNonEmpty(SECRET_TTS_API_URL) && WiFi.status() == WL_CONNECTED) {
            if (speakOpenAi(text, outErr, deltaCb, deltaCtx) || stopRequested_) {
                return !stopRequested_;
            }
            Serial.printf("[TTS] OpenAI failed (%s), falling back to local ESP-TTS\n", outErr.c_str());
        }
        return speakLocal(text, outErr, deltaCb, deltaCtx);
    }

    if (settings_.ttsProvider == "auto") {
        if (WiFi.status() == WL_CONNECTED) {
            if (isVolcConfigured()) {
                if (speakVolcengine(text, outErr, deltaCb, deltaCtx) || stopRequested_) {
                    return !stopRequested_;
                }
                Serial.printf("[TTS] Volcengine failed (%s), falling back to local ESP-TTS\n",
                              outErr.c_str());
            } else if (isCloudConfigured()) {
                bool ok = useGeminiProvider()
                              ? speakGemini(text, outErr, deltaCb, deltaCtx)
                              : speakOpenAi(text, outErr, deltaCb, deltaCtx);
                if (ok || stopRequested_) {
                    return ok;
                }
                Serial.printf("[TTS] Cloud failed (%s), falling back to local ESP-TTS\n", outErr.c_str());
            }
        }
        return speakLocal(text, outErr, deltaCb, deltaCtx);
    }

    // Cloud-only mode
    if (WiFi.status() != WL_CONNECTED) {
        outErr = "Wi-Fi 未连接";
        return false;
    }
    if (isVolcConfigured()) {
        return speakVolcengine(text, outErr, deltaCb, deltaCtx);
    }
    return useGeminiProvider()
               ? speakGemini(text, outErr, deltaCb, deltaCtx)
               : speakOpenAi(text, outErr, deltaCb, deltaCtx);
}

bool TtsEngine::speakLocal(const std::string &text, std::string &outErr,
                           TtsTextDeltaCallback deltaCb, void *deltaCtx) {
    if (localTts_ == nullptr || audioOut_ == nullptr) {
        outErr = "本地离线语音未就绪";
        return false;
    }

    const std::string clean = prepareLocalChineseText(text);
    if (clean.empty()) {
        return false;
    }

    audioOut_->setSampleRate(localSampleRate_);

    // Single continuous parse avoids artificial pauses between punctuation clauses
    if (!esp_tts_parse_chinese(localTts_, clean.c_str())) {
        outErr = "本地语音文本解析失败";
        return false;
    }

    const unsigned int speed =
        resolveLocalSpeed(settings_.ttsLocalSpeed, settings_.ttsSpeechSpeed);

    constexpr size_t DMA_LATENCY_SAMPLES = 8 * 384;  // Matches AudioOutput DMA queue (192 ms @ 16 kHz)
    SyncTextEmitter emitter(text, localSampleRate_, deltaCb, deltaCtx, settings_.ttsTextSyncSpeed);
    const uint32_t t0 = millis();
    size_t writtenSamples = 0;
    bool interrupted = false;

    const UBaseType_t prevPrio = uxTaskPriorityGet(nullptr);
    if (prevPrio < 6) {
        vTaskPrioritySet(nullptr, 6);
    }

    // Emit initial character right as first audio begins streaming
    if (deltaCb != nullptr) {
        emitter.updateByAudibleSamples(0, speed);
    }

    while (!interrupted) {
        if (stopRequested_) {
            interrupted = true;
            break;
        }
        int len = 0;
        short *pcm = esp_tts_stream_play(localTts_, &len, speed);
        if (pcm == nullptr || len <= 0) {
            break;
        }

        size_t offset = 0;
        while (offset < static_cast<size_t>(len)) {
            if (stopRequested_) {
                interrupted = true;
                break;
            }
            size_t slice = static_cast<size_t>(len) - offset;
            if (slice > 512) slice = 512;
            const size_t wrote = audioOut_->writePcm16(pcm + offset, slice, 300);
            offset += slice;
            writtenSamples += wrote;
            if (!stopRequested_ && deltaCb != nullptr) {
                const size_t audible = (writtenSamples > DMA_LATENCY_SAMPLES)
                                           ? (writtenSamples - DMA_LATENCY_SAMPLES)
                                           : 0;
                emitter.updateByAudibleSamples(audible, speed);
            }
        }
    }

    esp_tts_stream_reset(localTts_);

    if (interrupted) {
        audioOut_->writeSilenceMs(20);
    } else {
        // Drain the DMA queue smoothly so final characters appear right as the last syllable plays
        int16_t zeros[256] = {0};
        const size_t drainTarget = (writtenSamples < DMA_LATENCY_SAMPLES)
                                       ? writtenSamples
                                       : DMA_LATENCY_SAMPLES;
        size_t drained = 0;
        while (drained < drainTarget && !stopRequested_) {
            size_t slice = drainTarget - drained;
            if (slice > 256) slice = 256;
            audioOut_->writePcm16(zeros, slice, 200);
            drained += slice;
            if (!stopRequested_ && deltaCb != nullptr) {
                size_t audible = (writtenSamples > DMA_LATENCY_SAMPLES)
                                     ? (writtenSamples - DMA_LATENCY_SAMPLES + drained)
                                     : drained;
                if (audible > writtenSamples) audible = writtenSamples;
                emitter.updateByAudibleSamples(audible, speed);
            }
        }
        if (stopRequested_) {
            interrupted = true;
        }
        audioOut_->writeSilenceMs(20);
    }

    if (prevPrio < 6) {
        vTaskPrioritySet(nullptr, prevPrio);
    }

    if (interrupted) {
        Serial.println("[TTS] Local playback interrupted");
        return false;
    }
    emitter.flushRemaining();
    const uint32_t audioMs = static_cast<uint32_t>((writtenSamples * 1000ULL) / localSampleRate_);
    Serial.printf("[TTS] Local played %lu ms audio (%lu ms wall, %lu Hz)\n",
                  static_cast<unsigned long>(audioMs),
                  static_cast<unsigned long>(millis() - t0),
                  static_cast<unsigned long>(localSampleRate_));
    return writtenSamples > 0;
}

bool TtsEngine::speakVolcengine(const std::string &text, std::string &outErr,
                                TtsTextDeltaCallback deltaCb, void *deltaCtx) {
    const char *url = SECRET_VOLC_TTS_API_URL;
    const char *appId = isNonEmpty(SECRET_VOLC_TTS_APP_ID) ? SECRET_VOLC_TTS_APP_ID : SECRET_VOLC_APP_ID;
    const char *token =
        isNonEmpty(SECRET_VOLC_TTS_ACCESS_TOKEN) ? SECRET_VOLC_TTS_ACCESS_TOKEN : SECRET_VOLC_ACCESS_TOKEN;
    const char *voice = isNonEmpty(SECRET_VOLC_TTS_VOICE) ? SECRET_VOLC_TTS_VOICE : "zh_female_vv_uranus_bigtts";
    const char *resourceId =
        isNonEmpty(SECRET_VOLC_TTS_RESOURCE_ID) ? SECRET_VOLC_TTS_RESOURCE_ID : "seed-tts-2.0";
    const char *cluster = isNonEmpty(SECRET_VOLC_TTS_CLUSTER) ? SECRET_VOLC_TTS_CLUSTER : "volcano_tts";

    if (!isNonEmpty(url) || !isNonEmpty(appId) || !isNonEmpty(token)) {
        outErr = "火山语音合成未配置";
        return false;
    }

    const bool useV1 = strContains(url, "/api/v1/tts");
    const uint32_t sampleRate =
        (settings_.ttsSampleRate >= 8000 && settings_.ttsSampleRate <= 48000) ? settings_.ttsSampleRate : 24000;
    const std::string reqId = generateUuidV4();

    cJSON *req = cJSON_CreateObject();
    if (useV1) {
        cJSON *appObj = cJSON_AddObjectToObject(req, "app");
        cJSON_AddStringToObject(appObj, "appid", appId);
        cJSON_AddStringToObject(appObj, "token", token);
        cJSON_AddStringToObject(appObj, "cluster", cluster);

        cJSON *userObj = cJSON_AddObjectToObject(req, "user");
        cJSON_AddStringToObject(userObj, "uid", "pocketai_esp32s3");

        cJSON *audioObj = cJSON_AddObjectToObject(req, "audio");
        cJSON_AddStringToObject(audioObj, "voice_type", voice);
        cJSON_AddStringToObject(audioObj, "encoding", "pcm");
        cJSON_AddNumberToObject(audioObj, "rate", static_cast<double>(sampleRate));
        cJSON_AddNumberToObject(audioObj, "speed_ratio", settings_.ttsSpeechSpeed);
        cJSON_AddNumberToObject(audioObj, "volume_ratio", 1.0);
        cJSON_AddNumberToObject(audioObj, "pitch_ratio", 1.0);

        cJSON *reqObj = cJSON_AddObjectToObject(req, "request");
        cJSON_AddStringToObject(reqObj, "reqid", reqId.c_str());
        cJSON_AddStringToObject(reqObj, "text", text.c_str());
        cJSON_AddStringToObject(reqObj, "text_type", "plain");
        cJSON_AddStringToObject(reqObj, "operation", "query");
    } else {
        // Volcengine OpenSpeech V3 unidirectional HTTP streaming API
        cJSON *userObj = cJSON_AddObjectToObject(req, "user");
        cJSON_AddStringToObject(userObj, "uid", "pocketai_esp32s3");

        cJSON *reqParams = cJSON_AddObjectToObject(req, "req_params");
        cJSON_AddStringToObject(reqParams, "text", text.c_str());
        cJSON_AddStringToObject(reqParams, "speaker", voice);

        int speechRate = static_cast<int>(roundf((settings_.ttsSpeechSpeed - 1.0f) * 100.0f));
        if (speechRate < -50) speechRate = -50;
        if (speechRate > 100) speechRate = 100;

        cJSON *audioParams = cJSON_AddObjectToObject(reqParams, "audio_params");
        cJSON_AddStringToObject(audioParams, "format", "pcm");
        cJSON_AddNumberToObject(audioParams, "sample_rate", static_cast<double>(sampleRate));
        cJSON_AddNumberToObject(audioParams, "speech_rate", speechRate);
    }

    char *payload = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (payload == nullptr) {
        outErr = "火山 TTS 请求构造失败";
        return false;
    }

    PsramPcmBuffer pcmBuf;
    if (!pcmBuf.ready()) {
        cJSON_free(payload);
        outErr = "PSRAM 音频缓存分配失败";
        return false;
    }

    HTTPClient http;
    WiFiClient plainClient;
    WiFiClientSecure tlsClient;
    const char *headerKeys[] = {"Transfer-Encoding"};
    bool begun = false;
    if (isHttps(url)) {
        tlsClient.setInsecure();
        tlsClient.setTimeout(settings_.httpTimeoutMs);
        tlsClient.setHandshakeTimeout(12);
        begun = http.begin(tlsClient, url);
    } else {
        begun = http.begin(plainClient, url);
    }
    if (!begun) {
        cJSON_free(payload);
        outErr = "无法连接火山 TTS 服务";
        return false;
    }

    http.collectHeaders(headerKeys, 1);
    http.setConnectTimeout(10000);
    http.setAcceptEncoding("identity");
    http.setTimeout(settings_.httpTimeoutMs);
    http.addHeader("Content-Type", "application/json");
    if (useV1) {
        // Volcengine V1 requires a semicolon after Bearer: "Bearer;<token>"
        http.addHeader("Authorization", String("Bearer;") + token);
    } else {
        http.addHeader("X-Api-App-Id", appId);
        http.addHeader("X-Api-Access-Key", token);
        http.addHeader("X-Api-Resource-Id", resourceId);
        http.addHeader("X-Api-Request-Id", reqId.c_str());
    }

    const uint32_t t0 = millis();
    const int code = http.POST(reinterpret_cast<uint8_t *>(payload), strlen(payload));
    cJSON_free(payload);

    if (code <= 0) {
        Serial.printf("[TTS] Volcengine HTTP error: %s\n", http.errorToString(code).c_str());
        http.end();
        outErr = "火山 TTS 网络超时";
        return false;
    }
    if (code < 200 || code >= 300) {
        const String resp = http.getString();
        Serial.printf("[TTS] Volcengine HTTP %d: %s\n", code, resp.c_str());
        http.end();
        outErr = "火山 TTS 接口错误 (" + std::to_string(code) + ")";
        return false;
    }

    String te = http.header("Transfer-Encoding");
    te.toLowerCase();
    const int contentLen = http.getSize();
    const bool isChunked = (te.indexOf("chunked") >= 0) || (contentLen < 0);

    VolcAudioJsonParser parser(pcmBuf);
    NetworkClient *stream = http.getStreamPtr();
    if (stream != nullptr) {
        readHttpBodyStream(*stream, isChunked, contentLen, settings_.httpTimeoutMs + 15000,
                           stopRequested_,
                           [&](const uint8_t *buf, size_t n) { parser.feed(buf, n); });
    }
    parser.finish();
    http.end();

    if (stopRequested_) {
        Serial.println("[TTS] Volcengine aborted by user");
        return false;
    }
    if (pcmBuf.samples() == 0) {
        Serial.printf("[TTS] Volcengine empty audio | diag=%s\n", parser.diag().c_str());
        outErr = "火山 TTS 未返回音频";
        return false;
    }

    const uint32_t dlMs = millis() - t0;
    const uint32_t audioMs = static_cast<uint32_t>((pcmBuf.samples() * 1000ULL) / sampleRate);
    Serial.printf("[TTS] Volcengine(%s) dl=%lu ms | play=%lu ms (%lu Hz)\n",
                  useV1 ? "v1" : "v3",
                  static_cast<unsigned long>(dlMs),
                  static_cast<unsigned long>(audioMs),
                  static_cast<unsigned long>(sampleRate));

    audioOut_->setSampleRate(sampleRate);
    SyncTextEmitter emitter(text, sampleRate, deltaCb, deltaCtx, settings_.ttsTextSyncSpeed);
    const bool finished = audioOut_->playPcmBuffer(
        pcmBuf.data(), pcmBuf.samples(),
        deltaCb ? SyncTextEmitter::onProgress : nullptr,
        deltaCb ? &emitter : nullptr);
    if (finished) {
        emitter.flushRemaining();
    } else {
        Serial.println("[TTS] Playback interrupted");
    }
    return finished;
}

bool TtsEngine::speakGemini(const std::string &text, std::string &outErr,
                            TtsTextDeltaCallback deltaCb, void *deltaCtx) {
    const char *apiKey = isNonEmpty(SECRET_TTS_API_KEY) ? SECRET_TTS_API_KEY : SECRET_LLM_API_KEY;
    const std::string model = isNonEmpty(SECRET_TTS_MODEL) ? SECRET_TTS_MODEL : settings_.ttsModel;
    const std::string voice = isNonEmpty(SECRET_TTS_VOICE) ? SECRET_TTS_VOICE : settings_.ttsVoice;

    std::string url;
    if (isNonEmpty(SECRET_TTS_API_URL)) {
        url = SECRET_TTS_API_URL;
    } else {
        url = "https://generativelanguage.googleapis.com/v1beta/models/" + model + ":generateContent";
    }
    url += (url.find('?') == std::string::npos) ? "?key=" : "&key=";
    url += apiKey;

    cJSON *req = cJSON_CreateObject();
    cJSON *contents = cJSON_AddArrayToObject(req, "contents");
    cJSON *contentObj = cJSON_CreateObject();
    cJSON *parts = cJSON_AddArrayToObject(contentObj, "parts");
    cJSON *partObj = cJSON_CreateObject();
    std::string pacingHint;
    if (settings_.ttsSpeechSpeed >= 1.25f) {
        pacingHint = "（请用较快语速朗读）";
    } else if (settings_.ttsSpeechSpeed > 1.05f) {
        pacingHint = "（请用稍快语速朗读）";
    } else if (settings_.ttsSpeechSpeed <= 0.75f) {
        pacingHint = "（请用较慢语速朗读）";
    } else if (settings_.ttsSpeechSpeed < 0.95f) {
        pacingHint = "（请用稍慢语速朗读）";
    }
    const std::string prompt = settings_.ttsStylePrompt + pacingHint + text;
    cJSON_AddStringToObject(partObj, "text", prompt.c_str());
    cJSON_AddItemToArray(parts, partObj);
    cJSON_AddItemToArray(contents, contentObj);

    cJSON *genCfg = cJSON_AddObjectToObject(req, "generationConfig");
    cJSON *modalities = cJSON_AddArrayToObject(genCfg, "responseModalities");
    cJSON_AddItemToArray(modalities, cJSON_CreateString("AUDIO"));

    cJSON *speechCfg = cJSON_AddObjectToObject(genCfg, "speechConfig");
    cJSON *voiceCfg = cJSON_AddObjectToObject(speechCfg, "voiceConfig");
    cJSON *prebuilt = cJSON_AddObjectToObject(voiceCfg, "prebuiltVoiceConfig");
    cJSON_AddStringToObject(prebuilt, "voiceName", voice.empty() ? "Kore" : voice.c_str());

    char *payload = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (payload == nullptr) {
        outErr = "TTS 请求构造失败";
        return false;
    }

    PsramPcmBuffer pcmBuf;
    if (!pcmBuf.ready()) {
        cJSON_free(payload);
        outErr = "PSRAM 音频缓存分配失败";
        return false;
    }

    HTTPClient http;
    WiFiClientSecure tlsClient;
    const char *headerKeys[] = {"Transfer-Encoding"};
    tlsClient.setInsecure();
    tlsClient.setTimeout(settings_.httpTimeoutMs);
    tlsClient.setHandshakeTimeout(12);

    if (!http.begin(tlsClient, url.c_str())) {
        cJSON_free(payload);
        outErr = "无法连接 TTS 服务";
        return false;
    }

    http.collectHeaders(headerKeys, 1);
    http.setConnectTimeout(10000);
    http.setAcceptEncoding("identity");
    http.setTimeout(settings_.httpTimeoutMs);
    http.addHeader("Content-Type", "application/json");

    const uint32_t t0 = millis();
    const int code = http.POST(reinterpret_cast<uint8_t *>(payload), strlen(payload));
    cJSON_free(payload);

    if (code <= 0) {
        Serial.printf("[TTS] Gemini HTTP error: %s\n", http.errorToString(code).c_str());
        http.end();
        outErr = "TTS 网络超时";
        return false;
    }
    if (code < 200 || code >= 300) {
        const String resp = http.getString();
        Serial.printf("[TTS] Gemini HTTP %d: %s\n", code, resp.c_str());
        http.end();
        outErr = "TTS 接口错误 (" + std::to_string(code) + ")";
        return false;
    }

    String te = http.header("Transfer-Encoding");
    te.toLowerCase();
    const int contentLen = http.getSize();
    const bool isChunked = (te.indexOf("chunked") >= 0) || (contentLen < 0);

    GeminiAudioJsonParser parser(pcmBuf, settings_.ttsSampleRate);
    NetworkClient *stream = http.getStreamPtr();
    if (stream != nullptr) {
        readHttpBodyStream(*stream, isChunked, contentLen, settings_.httpTimeoutMs + 15000,
                           stopRequested_,
                           [&](const uint8_t *buf, size_t n) { parser.feed(buf, n); });
    }
    parser.finish();
    http.end();

    if (stopRequested_) {
        Serial.println("[TTS] Gemini aborted by user");
        return false;
    }
    if (pcmBuf.samples() == 0) {
        outErr = "TTS 未返回音频";
        return false;
    }

    const uint32_t dlMs = millis() - t0;
    const uint32_t audioMs = static_cast<uint32_t>((pcmBuf.samples() * 1000ULL) / parser.sampleRate());
    Serial.printf("[TTS] Gemini dl=%lu ms | play=%lu ms (%lu Hz)\n",
                  static_cast<unsigned long>(dlMs),
                  static_cast<unsigned long>(audioMs),
                  static_cast<unsigned long>(parser.sampleRate()));

    audioOut_->setSampleRate(parser.sampleRate());
    SyncTextEmitter emitter(text, parser.sampleRate(), deltaCb, deltaCtx, settings_.ttsTextSyncSpeed);
    const bool finished = audioOut_->playPcmBuffer(
        pcmBuf.data(), pcmBuf.samples(),
        deltaCb ? SyncTextEmitter::onProgress : nullptr,
        deltaCb ? &emitter : nullptr);
    if (finished) {
        emitter.flushRemaining();
    } else {
        Serial.println("[TTS] Playback interrupted");
    }
    return finished;
}

bool TtsEngine::speakOpenAi(const std::string &text, std::string &outErr,
                            TtsTextDeltaCallback deltaCb, void *deltaCtx) {
    const char *url = SECRET_TTS_API_URL;
    const char *apiKey = SECRET_TTS_API_KEY;
    const std::string model = isNonEmpty(SECRET_TTS_MODEL) ? SECRET_TTS_MODEL : "tts-1";
    const std::string voice = isNonEmpty(SECRET_TTS_VOICE) ? SECRET_TTS_VOICE : "alloy";

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "model", model.c_str());
    cJSON_AddStringToObject(req, "input", text.c_str());
    cJSON_AddStringToObject(req, "voice", voice.c_str());
    cJSON_AddStringToObject(req, "response_format", "pcm");
    cJSON_AddNumberToObject(req, "speed", settings_.ttsSpeechSpeed);

    char *payload = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (payload == nullptr) {
        outErr = "TTS 请求构造失败";
        return false;
    }

    PsramPcmBuffer pcmBuf;
    if (!pcmBuf.ready()) {
        cJSON_free(payload);
        outErr = "PSRAM 音频缓存分配失败";
        return false;
    }

    HTTPClient http;
    WiFiClient plainClient;
    WiFiClientSecure tlsClient;
    const char *headerKeys[] = {"Transfer-Encoding"};
    bool begun = false;
    if (isHttps(url)) {
        tlsClient.setInsecure();
        tlsClient.setTimeout(settings_.httpTimeoutMs);
        tlsClient.setHandshakeTimeout(12);
        begun = http.begin(tlsClient, url);
    } else {
        begun = http.begin(plainClient, url);
    }
    if (!begun) {
        cJSON_free(payload);
        outErr = "无法连接 TTS 服务";
        return false;
    }

    http.collectHeaders(headerKeys, 1);
    http.setConnectTimeout(10000);
    http.setAcceptEncoding("identity");
    http.setTimeout(settings_.httpTimeoutMs);
    if (isNonEmpty(apiKey)) {
        http.addHeader("Authorization", String("Bearer ") + apiKey);
    }
    http.addHeader("Content-Type", "application/json");

    const uint32_t t0 = millis();
    const int code = http.POST(reinterpret_cast<uint8_t *>(payload), strlen(payload));
    cJSON_free(payload);

    if (code <= 0) {
        Serial.printf("[TTS] OpenAI HTTP error: %s\n", http.errorToString(code).c_str());
        http.end();
        outErr = "TTS 网络超时";
        return false;
    }
    if (code < 200 || code >= 300) {
        const String resp = http.getString();
        Serial.printf("[TTS] OpenAI HTTP %d: %s\n", code, resp.c_str());
        http.end();
        outErr = "TTS 接口错误 (" + std::to_string(code) + ")";
        return false;
    }

    String te = http.header("Transfer-Encoding");
    te.toLowerCase();
    const int contentLen = http.getSize();
    const bool isChunked = (te.indexOf("chunked") >= 0) || (contentLen < 0);

    uint32_t playRate = settings_.ttsSampleRate;
    uint8_t headerBuf[44];
    size_t headerLen = 0;
    bool headerChecked = false;

    NetworkClient *stream = http.getStreamPtr();
    if (stream != nullptr) {
        readHttpBodyStream(*stream, isChunked, contentLen, settings_.httpTimeoutMs + 15000,
                           stopRequested_,
                           [&](const uint8_t *buf, size_t n) {
                               size_t off = 0;
                               if (!headerChecked) {
                                   while (off < n && headerLen < 44) {
                                       headerBuf[headerLen++] = buf[off++];
                                       if (headerLen == 4 && memcmp(headerBuf, "RIFF", 4) != 0) {
                                           headerChecked = true;
                                           pcmBuf.pushBytes(headerBuf, headerLen);
                                           break;
                                       }
                                   }
                                   if (!headerChecked && headerLen == 44) {
                                       headerChecked = true;
                                       if (memcmp(headerBuf, "RIFF", 4) == 0 &&
                                           memcmp(headerBuf + 8, "WAVE", 4) == 0) {
                                           uint32_t wavRate = 0;
                                           memcpy(&wavRate, headerBuf + 24, 4);
                                           if (wavRate >= 8000 && wavRate <= 48000) {
                                               playRate = wavRate;
                                           }
                                       } else {
                                           pcmBuf.pushBytes(headerBuf, headerLen);
                                       }
                                   }
                               }
                               if (headerChecked && off < n) {
                                   pcmBuf.pushBytes(buf + off, n - off);
                               }
                           });
    }
    if (!headerChecked && headerLen > 0) {
        pcmBuf.pushBytes(headerBuf, headerLen);
    }
    http.end();

    if (stopRequested_) {
        Serial.println("[TTS] OpenAI aborted by user");
        return false;
    }
    if (pcmBuf.samples() == 0) {
        outErr = "TTS 未返回音频";
        return false;
    }

    const uint32_t dlMs = millis() - t0;
    const uint32_t audioMs = static_cast<uint32_t>((pcmBuf.samples() * 1000ULL) / playRate);
    Serial.printf("[TTS] OpenAI dl=%lu ms | play=%lu ms (%lu Hz)\n",
                  static_cast<unsigned long>(dlMs),
                  static_cast<unsigned long>(audioMs),
                  static_cast<unsigned long>(playRate));

    audioOut_->setSampleRate(playRate);
    SyncTextEmitter emitter(text, playRate, deltaCb, deltaCtx, settings_.ttsTextSyncSpeed);
    const bool finished = audioOut_->playPcmBuffer(
        pcmBuf.data(), pcmBuf.samples(),
        deltaCb ? SyncTextEmitter::onProgress : nullptr,
        deltaCb ? &emitter : nullptr);
    if (finished) {
        emitter.flushRemaining();
    } else {
        Serial.println("[TTS] Playback interrupted");
    }
    return finished;
}
