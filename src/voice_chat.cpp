#include "voice_chat.h"
#include "phone_controller.h"
#include "secrets_gen.h"
#include "tts_engine.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <math.h>
#include <mbedtls/base64.h>
#include <stdio.h>
#include <string.h>

namespace {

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

bool isNonEmpty(const char *s) {
    return s != nullptr && s[0] != '\0';
}

bool isHttps(const char *url) {
    return url != nullptr && strncmp(url, "https://", 8) == 0;
}

bool urlContains(const char *url, const char *needle) {
    return url != nullptr && needle != nullptr && strstr(url, needle) != nullptr;
}

std::string trimWhitespace(const std::string &in) {
    size_t start = 0;
    while (start < in.size() &&
           (in[start] == ' ' || in[start] == '\n' || in[start] == '\r' || in[start] == '\t')) {
        ++start;
    }
    size_t end = in.size();
    while (end > start &&
           (in[end - 1] == ' ' || in[end - 1] == '\n' || in[end - 1] == '\r' || in[end - 1] == '\t')) {
        --end;
    }
    return in.substr(start, end - start);
}

bool isPunctuationOnly(const std::string &text) {
    static const char *const kSkip[] = {
        "。", "，", "、", "？", "！", "…", "—", "“", "”", "‘", "’", "（", "）", "：", "；"
    };
    size_t i = 0;
    while (i < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                return false;
            }
            ++i;
            continue;
        }
        bool matched = false;
        for (const char *p : kSkip) {
            size_t plen = strlen(p);
            if (i + plen <= text.size() && text.compare(i, plen, p) == 0) {
                i += plen;
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }
    return true;
}

}  // namespace

float VoiceChat::computeRmsDb(const int16_t *pcm, size_t samples) {
    if (pcm == nullptr || samples == 0) {
        return -90.0f;
    }
    double sumSq = 0.0;
    for (size_t i = 0; i < samples; ++i) {
        const double v = static_cast<double>(pcm[i]);
        sumSq += v * v;
    }
    const double rms = sqrt(sumSq / static_cast<double>(samples));
    if (rms < 1.0) {
        return -90.0f;
    }
    return static_cast<float>(20.0 * log10(rms / 32768.0));
}

bool VoiceChat::isHallucination(const std::string &text) {
    if (text.empty() || isPunctuationOnly(text)) return true;
    static const char *const kNoisePhrases[] = {
        "请不吝点赞",
        "订阅",
        "明镜与点点",
        "字幕由",
        "谢谢观看",
        "感谢观看",
        "谢谢大家",
        "优优独播剧场",
        "YoYo Television",
        "Subtitles by",
        "Amara.org",
        "MBC",
        "简体中文日常语音对话",
        "以下是普通话的句子",
    };
    for (const char *p : kNoisePhrases) {
        if (text.find(p) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool VoiceChat::begin(const AppSettings &settings) {
    settings_ = settings;
    maxSamples_ = (settings_.sampleRate * settings_.maxRecordMs) / 1000;
    if (maxSamples_ < settings_.sampleRate) {
        maxSamples_ = settings_.sampleRate;
    }

    pcmBuf_ = static_cast<int16_t *>(
        heap_caps_malloc(maxSamples_ * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (pcmBuf_ == nullptr) {
        Serial.println("[VoiceChat] Failed to allocate PSRAM audio buffer");
        return false;
    }

    preRollCap_ = (settings_.sampleRate * settings_.preRollMs) / 1000;
    if (preRollCap_ > 0) {
        preRollBuf_ = static_cast<int16_t *>(
            heap_caps_malloc(preRollCap_ * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (preRollBuf_ == nullptr) {
            preRollCap_ = 0;
        }
    }

    if (settings_.nsEnabled && settings_.sampleRate == 16000) {
        int mode = settings_.nsMode;
        if (mode < 0) mode = 0;
        if (mode > 2) mode = 2;
        nsInst_ = ns_pro_create(10, mode, static_cast<int>(settings_.sampleRate));
        nsInCount_ = 0;
        if (nsInst_ != nullptr) {
            Serial.printf("[VoiceChat] WebRTC NS Pro ready (mode=%d, 10ms)\n", mode);
        } else {
            Serial.println("[VoiceChat] WebRTC NS Pro init failed, running without NS");
        }
    }

    eventQueue_ = xQueueCreateWithCaps(24, sizeof(ChatEvent), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (eventQueue_ == nullptr) {
        Serial.println("[VoiceChat] Failed to create PSRAM eventQueue");
        return false;
    }

    // Pin persistent chat_worker to Core 0 with PSRAM stack to preserve internal DRAM for Wi-Fi + BLE + TLS
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        workerTaskEntry, "chat_worker", 12288, this, 4, &workerTask_, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS || workerTask_ == nullptr) {
        Serial.println("[VoiceChat] Failed to create persistent worker task");
        return false;
    }

    Serial.printf("[VoiceChat] Worker ready | LLM=%s | STT=%s | LocalSTT=%s | IntHeap=%lu B (maxBlk=%lu B)\n",
                  useVolcLlm() ? "Volcengine" : "Google/OpenAI",
                  useVolcStt() ? "Volcengine" : "Groq/OpenAI",
                  hasLocalSttConfig() ? "ON" : "OFF",
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
    return true;
}

void VoiceChat::connectWiFi() {
    if (!isNonEmpty(SECRET_WIFI_SSID)) {
        Serial.println("[VoiceChat] WIFI_SSID is empty in .env, running in offline mode");
        return;
    }

    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(SECRET_WIFI_SSID, SECRET_WIFI_PASSWORD);

    Serial.printf("[VoiceChat] Connecting WiFi '%s'", SECRET_WIFI_SSID);
    const uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start) < settings_.wifiTimeoutMs) {
        delay(200);
        Serial.print(".");
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("[VoiceChat] WiFi connected, IP=%s\n", WiFi.localIP().toString().c_str());
    } else {
        Serial.println("[VoiceChat] WiFi connection timed out (will retry in background)");
    }
}

bool VoiceChat::isWiFiConnected() const {
    return WiFi.status() == WL_CONNECTED;
}

bool VoiceChat::hasLocalSttConfig() const {
    return isNonEmpty(SECRET_LOCAL_STT_API_URL);
}

bool VoiceChat::hasVolcLlmConfig() const {
    return isNonEmpty(SECRET_VOLC_LLM_API_URL) && isNonEmpty(SECRET_VOLC_LLM_API_KEY) &&
           isNonEmpty(SECRET_VOLC_LLM_MODEL);
}

bool VoiceChat::hasDefaultLlmConfig() const {
    return isNonEmpty(SECRET_LLM_API_URL) && isNonEmpty(SECRET_LLM_API_KEY);
}

bool VoiceChat::hasVolcSttConfig() const {
    const char *appId = isNonEmpty(SECRET_VOLC_STT_APP_ID) ? SECRET_VOLC_STT_APP_ID : SECRET_VOLC_APP_ID;
    const char *token =
        isNonEmpty(SECRET_VOLC_STT_ACCESS_TOKEN) ? SECRET_VOLC_STT_ACCESS_TOKEN : SECRET_VOLC_ACCESS_TOKEN;
    return isNonEmpty(appId) && isNonEmpty(token) && isNonEmpty(SECRET_VOLC_STT_API_URL);
}

bool VoiceChat::hasDefaultSttConfig() const {
    return isNonEmpty(SECRET_STT_API_URL) && isNonEmpty(SECRET_STT_API_KEY);
}

bool VoiceChat::useVolcLlm() const {
    if (settings_.llmProvider == "volcengine") {
        return true;
    }
    if (settings_.llmProvider == "google" || settings_.llmProvider == "gemini" ||
        settings_.llmProvider == "openai" || settings_.llmProvider == "default") {
        return false;
    }
    return hasVolcLlmConfig();
}

bool VoiceChat::useVolcStt() const {
    if (settings_.sttProvider == "volcengine") {
        return true;
    }
    if (settings_.sttProvider == "groq" || settings_.sttProvider == "openai" ||
        settings_.sttProvider == "default") {
        return false;
    }
    return hasVolcSttConfig();
}

bool VoiceChat::isSttRateLimited(uint32_t nowMs) {
    if (!settings_.stt429Fallback || !sttRateLimited_) {
        return false;
    }
    if (settings_.sttFallbackCooldownMs > 0 &&
        static_cast<int32_t>(nowMs - sttFallbackUntilMs_) >= 0) {
        sttRateLimited_ = false;
        Serial.println("[STT] 429 cooldown expired, resuming primary STT");
        return false;
    }
    return true;
}

void VoiceChat::markSttRateLimited(uint32_t nowMs) {
    if (!settings_.stt429Fallback) {
        return;
    }
    const bool alreadyLimited = sttRateLimited_;
    sttRateLimited_ = true;
    sttFallbackUntilMs_ = nowMs + settings_.sttFallbackCooldownMs;
    if (!alreadyLimited) {
        if (hasLocalSttConfig()) {
            Serial.printf("[STT] HTTP 429 -> switching to LOCAL_STT (%s), live_stt paused (%lu s)\n",
                          SECRET_LOCAL_STT_API_URL,
                          static_cast<unsigned long>(settings_.sttFallbackCooldownMs / 1000));
        } else if (!useVolcStt() && hasVolcSttConfig()) {
            Serial.printf("[STT] HTTP 429 -> switching to Volcengine STT, live_stt paused (%lu s)\n",
                          static_cast<unsigned long>(settings_.sttFallbackCooldownMs / 1000));
        } else if (useVolcStt() && hasDefaultSttConfig()) {
            Serial.printf("[STT] HTTP 429 -> switching to Groq/OpenAI STT, live_stt paused (%lu s)\n",
                          static_cast<unsigned long>(settings_.sttFallbackCooldownMs / 1000));
        } else {
            Serial.printf("[STT] HTTP 429 -> switching to Direct Audio LLM, live_stt paused (%lu s)\n",
                          static_cast<unsigned long>(settings_.sttFallbackCooldownMs / 1000));
        }
    }
}

bool VoiceChat::hasApiConfig() const {
    if (!isNonEmpty(SECRET_WIFI_SSID)) {
        return false;
    }
    const bool llmReady = useVolcLlm() ? hasVolcLlmConfig() : hasDefaultLlmConfig();
    if (!llmReady) {
        return false;
    }
    if (!settings_.directAudio) {
        const bool sttReady =
            (useVolcStt() ? hasVolcSttConfig() : hasDefaultSttConfig()) || hasLocalSttConfig();
        if (!sttReady) {
            return false;
        }
    }
    return true;
}

void VoiceChat::startRecording() {
    recordingEpoch_ = recordingEpoch_ + 1;
    recordedSamples_ = 0;
    lastSpeechSample_ = 0;
    activeSpeechSamples_ = 0;
    contSpeechSamples_ = 0;
    preRollWrite_ = 0;
    preRollFilled_ = 0;
    speechPeakDb_ = -90.0f;
    wakeCleared_ = false;
    speechConfirmed_ = false;
    recordDone_ = false;
    lastTranscribedSamples_ = 0;
    liveSnapSamples_ = 0;
    liveTranscript_.clear();
    const uint32_t now = millis();
    recordStartMs_ = now;
    lastSpeechMs_ = now;
    lastLiveSttMs_ = now;
    recording_ = true;
    float thresh = noiseFloorDb_ + settings_.snrMarginDb;
    if (settings_.vadEnergyThresholdDb > thresh) thresh = settings_.vadEnergyThresholdDb;
    Serial.printf("[LISTENING] Start | floor=%.1f dB | thresh=%.1f dB\n", noiseFloorDb_, thresh);
}

void VoiceChat::stopRecording() {
    recording_ = false;
    recordDone_ = true;
}

bool VoiceChat::hasValidSpeech() const {
    const size_t minSamples = (settings_.sampleRate * settings_.minRecordMs) / 1000;
    return speechConfirmed_ && recordedSamples_ >= minSamples;
}

size_t VoiceChat::denoiseFrame(const int16_t *in, size_t samples, int16_t *out, size_t outCap) {
    size_t produced = 0;
    size_t offset = 0;

    while (offset < samples) {
        size_t need = NS_FRAME_SAMPLES - nsInCount_;
        size_t avail = samples - offset;
        size_t take = (avail < need) ? avail : need;
        memcpy(nsInBuf_ + nsInCount_, in + offset, take * sizeof(int16_t));
        nsInCount_ += take;
        offset += take;

        if (nsInCount_ == NS_FRAME_SAMPLES) {
            if (produced + NS_FRAME_SAMPLES <= outCap) {
                ns_process(nsInst_, nsInBuf_, out + produced);
                produced += NS_FRAME_SAMPLES;
            }
            nsInCount_ = 0;
        }
    }
    return produced;
}

void VoiceChat::updateNoiseFloor(float frameDb, vad_state_t vad, bool idleMode) {
    if (frameDb < noiseFloorDb_) {
        noiseFloorDb_ = 0.88f * noiseFloorDb_ + 0.12f * frameDb;
    } else if (vad == VAD_SILENCE) {
        noiseFloorDb_ = 0.985f * noiseFloorDb_ + 0.015f * frameDb;
    }

    if (idleMode) {
        if (winFrames_ == 0 || frameDb < winMinDb_) {
            winMinDb_ = frameDb;
        }
        ++winFrames_;
        if (winFrames_ >= 48) {
            if (winMinDb_ > noiseFloorDb_) {
                noiseFloorDb_ = 0.70f * noiseFloorDb_ + 0.30f * winMinDb_;
            }
            winFrames_ = 0;
            winMinDb_ = 0.0f;
        }
    }

    if (noiseFloorDb_ < -72.0f) noiseFloorDb_ = -72.0f;
    if (noiseFloorDb_ > -26.0f) noiseFloorDb_ = -26.0f;
}

void VoiceChat::onAudioFrame(const int16_t *pcm, size_t samples, vad_state_t vad) {
    if (pcm == nullptr || samples == 0) {
        return;
    }

    // Do not let speaker playback pollute NS noise spectrum or ambient noise floor
    if (!recording_ && playbackActive_) {
        return;
    }

    // Run continuous 10 ms NS Pro even in IDLE so its noise spectrum stays adapted
    const int16_t *procPcm = pcm;
    size_t procSamples = samples;
    if (nsInst_ != nullptr) {
        procSamples = denoiseFrame(pcm, samples, nsOutBuf_, sizeof(nsOutBuf_) / sizeof(nsOutBuf_[0]));
        if (procSamples == 0) {
            return;
        }
        procPcm = nsOutBuf_;
    }

    const float frameDb = computeRmsDb(procPcm, procSamples);

    if (!recording_) {
        updateNoiseFloor(frameDb, vad, true);
        return;
    }

    if (pcmBuf_ == nullptr) {
        return;
    }

    const uint32_t now = millis();
    const uint32_t elapsed = now - recordStartMs_;
    float floorThreshDb = noiseFloorDb_ + settings_.snrMarginDb;
    if (settings_.vadEnergyThresholdDb > floorThreshDb) {
        floorThreshDb = settings_.vadEnergyThresholdDb;
    }

    // Phase 1: Ignore the brief trailing acoustic tail of the wake word
    if (!wakeCleared_) {
        if (elapsed < settings_.wakeGuardMs) {
            return;
        }
        if (vad == VAD_SILENCE || frameDb < floorThreshDb || elapsed >= settings_.wakeGuardMs + 220) {
            wakeCleared_ = true;
            recordStartMs_ = now;
            lastSpeechMs_ = now;
            activeSpeechSamples_ = 0;
            preRollWrite_ = 0;
            preRollFilled_ = 0;
        } else {
            return;
        }
    }

    // Phase 2: Wait for foreground user speech above adaptive noise floor
    if (!speechConfirmed_) {
        if (vad == VAD_SILENCE) {
            updateNoiseFloor(frameDb, vad, false);
        }

        if (preRollBuf_ != nullptr && preRollCap_ > 0) {
            for (size_t i = 0; i < procSamples; ++i) {
                preRollBuf_[preRollWrite_] = procPcm[i];
                preRollWrite_ = (preRollWrite_ + 1) % preRollCap_;
            }
            preRollFilled_ += procSamples;
            if (preRollFilled_ > preRollCap_) preRollFilled_ = preRollCap_;
        }

        const bool isFgSpeech = (vad == VAD_SPEECH) && (frameDb >= floorThreshDb);
        if (isFgSpeech) {
            activeSpeechSamples_ += procSamples;
            lastSpeechMs_ = now;
            if (speechPeakDb_ < -80.0f) {
                speechPeakDb_ = frameDb;
            } else {
                speechPeakDb_ = 0.75f * speechPeakDb_ + 0.25f * frameDb;
            }

            const size_t needSamples = (settings_.sampleRate * settings_.minSpeechMs) / 1000;
            if (activeSpeechSamples_ >= needSamples) {
                speechConfirmed_ = true;
                if (preRollBuf_ != nullptr && preRollFilled_ > 0) {
                    size_t startIdx = (preRollFilled_ == preRollCap_) ? preRollWrite_ : 0;
                    size_t firstPart = preRollCap_ - startIdx;
                    if (firstPart > preRollFilled_) firstPart = preRollFilled_;
                    size_t secondPart = preRollFilled_ - firstPart;

                    size_t dstPos = 0;
                    if (firstPart > 0 && dstPos + firstPart <= maxSamples_) {
                        memcpy(pcmBuf_ + dstPos, preRollBuf_ + startIdx, firstPart * sizeof(int16_t));
                        dstPos += firstPart;
                    }
                    if (secondPart > 0 && dstPos + secondPart <= maxSamples_) {
                        memcpy(pcmBuf_ + dstPos, preRollBuf_, secondPart * sizeof(int16_t));
                        dstPos += secondPart;
                    }
                    recordedSamples_ = dstPos;
                    lastSpeechSample_ = dstPos;
                }
                contSpeechSamples_ = activeSpeechSamples_;
                lastLiveSttMs_ = now;
                Serial.printf("[LISTENING] Speech confirmed | frame=%.1f dB | floor=%.1f dB\n",
                              frameDb, noiseFloorDb_);
            }
        } else {
            activeSpeechSamples_ =
                (activeSpeechSamples_ > procSamples) ? (activeSpeechSamples_ - procSamples) : 0;
            if ((now - recordStartMs_) >= settings_.noSpeechTimeoutMs) {
                recording_ = false;
                recordDone_ = true;
            }
        }
        return;
    }

    // Phase 3: Active foreground speech recording with noise-immune endpointing
    const size_t current = recordedSamples_;
    const size_t space = (current < maxSamples_) ? (maxSamples_ - current) : 0;
    const size_t toCopy = (procSamples < space) ? procSamples : space;

    if (toCopy > 0) {
        memcpy(pcmBuf_ + current, procPcm, toCopy * sizeof(int16_t));
        recordedSamples_ = current + toCopy;
    }

    float effectiveThreshDb = floorThreshDb;
    const size_t settleSamples = (settings_.sampleRate * 400) / 1000;
    if (recordedSamples_ >= settleSamples) {
        const float dropThreshDb = speechPeakDb_ - settings_.speechDropDb;
        if (dropThreshDb > effectiveThreshDb) {
            effectiveThreshDb = dropThreshDb;
        }
    }

    const bool isFgSpeech = (vad == VAD_SPEECH) && (frameDb >= effectiveThreshDb);
    if (isFgSpeech) {
        if (frameDb > speechPeakDb_) {
            speechPeakDb_ = 0.80f * speechPeakDb_ + 0.20f * frameDb;
        } else {
            speechPeakDb_ = 0.985f * speechPeakDb_ + 0.015f * frameDb;
        }

        contSpeechSamples_ += procSamples;
        const uint32_t gapMs = now - lastSpeechMs_;
        const size_t minContSamples = (settings_.sampleRate * settings_.minContinueSpeechMs) / 1000;
        if (gapMs <= 160 || contSpeechSamples_ >= minContSamples) {
            lastSpeechMs_ = now;
            lastSpeechSample_ = recordedSamples_;
        }
    } else {
        contSpeechSamples_ = 0;
        const float minPeak = floorThreshDb + 4.0f;
        if (speechPeakDb_ > minPeak) {
            speechPeakDb_ -= 0.06f;
            if (speechPeakDb_ < minPeak) speechPeakDb_ = minPeak;
        }
    }

    const uint32_t recordedMs = static_cast<uint32_t>((recordedSamples_ * 1000ULL) / settings_.sampleRate);

    if (recordedSamples_ >= maxSamples_) {
        recording_ = false;
        recordDone_ = true;
    } else if (recordedMs >= settings_.minRecordMs && (now - lastSpeechMs_) >= settings_.silenceTimeoutMs) {
        const size_t tailSamples = (settings_.sampleRate * 160) / 1000;
        if (lastSpeechSample_ + tailSamples < recordedSamples_) {
            recordedSamples_ = lastSpeechSample_ + tailSamples;
        }
        recording_ = false;
        recordDone_ = true;
    }
}

void VoiceChat::tickListening(uint32_t nowMs) {
    if (!recording_ || !speechConfirmed_ || !settings_.liveSttEnabled || settings_.directAudio) {
        return;
    }
    // Pause Live STT during HTTP 429 fallback cooldown to stop multiplying STT requests
    if (isSttRateLimited(nowMs)) {
        return;
    }
    const bool primarySttReady = useVolcStt() ? hasVolcSttConfig() : hasDefaultSttConfig();
    if (liveSttBusy_ || !isWiFiConnected() || !primarySttReady) {
        return;
    }

    const size_t speechEnd = lastSpeechSample_;
    const size_t minDeltaSamples = (settings_.sampleRate * 400) / 1000;
    if (speechEnd <= lastTranscribedSamples_ + minDeltaSamples) {
        return;
    }

    const bool intervalReached = (nowMs - lastLiveSttMs_) >= settings_.liveSttIntervalMs;
    const bool briefPause = (nowMs - lastSpeechMs_) >= 350 && (nowMs - lastLiveSttMs_) >= 500;
    if (!intervalReached && !briefPause) {
        return;
    }

    const size_t tail = (settings_.sampleRate * 120) / 1000;
    size_t snap = speechEnd + tail;
    if (snap > recordedSamples_) snap = recordedSamples_;

    liveSnapEpoch_ = recordingEpoch_;
    liveSnapSamples_ = snap;
    lastLiveSttMs_ = nowMs;
    liveSttBusy_ = true;

    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        liveSttTaskEntry, "live_stt", 8192, this, 3, nullptr, 1,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        liveSttBusy_ = false;
        Serial.println("[LiveSTT] Skipped (low internal heap)");
    }
}

void VoiceChat::liveSttTaskEntry(void *arg) {
    static_cast<VoiceChat *>(arg)->runLiveStt();
    vTaskDelete(nullptr);
}

void VoiceChat::runLiveStt() {
    const uint32_t myEpoch = liveSnapEpoch_;
    const size_t snap = liveSnapSamples_;
    std::string text;
    std::string err;
    int httpCode = 0;
    const uint32_t t0 = millis();

    if (transcribePrimary(snap, text, err, &httpCode)) {
        text = trimWhitespace(text);
        if (myEpoch == recordingEpoch_ && !text.empty() && !isHallucination(text)) {
            liveTranscript_ = text;
            lastTranscribedSamples_ = snap;
            Serial.printf("[LiveSTT] (%lu ms) %s\n",
                          static_cast<unsigned long>(millis() - t0), text.c_str());
            postEvent(ChatEventType::USER_DRAFT, text);
        }
    }
    liveSttBusy_ = false;
}

void VoiceChat::abortProcessing() {
    abortRequested_ = true;
    if (tts_ != nullptr) {
        tts_->requestStop();
    }
    if (eventQueue_ != nullptr) {
        xQueueReset(eventQueue_);
    }
}

bool VoiceChat::startProcessing() {
    if (workerTask_ == nullptr) {
        return false;
    }
    if (processing_) {
        const uint32_t waitStart = millis();
        while (processing_ && (millis() - waitStart) < 2000) {
            delay(10);
        }
        if (processing_) {
            Serial.println("[VoiceChat] Worker still busy, cannot start turn");
            return false;
        }
    }
    abortRequested_ = false;
    if (tts_ != nullptr) {
        tts_->clearStop();
    }
    workerMode_ = WorkerMode::CHAT;
    processing_ = true;
    xTaskNotifyGive(workerTask_);
    return true;
}

bool VoiceChat::startSpeakText(const std::string &text, bool isError) {
    if (workerTask_ == nullptr || processing_ || text.empty() || tts_ == nullptr ||
        (!tts_->isConfigured() && !(isError && tts_->isLocalReady()))) {
        return false;
    }
    abortRequested_ = false;
    tts_->clearStop();
    pendingSpeakText_ = text;
    pendingSpeakIsError_ = isError;
    workerMode_ = WorkerMode::SPEAK_ONLY;
    processing_ = true;
    xTaskNotifyGive(workerTask_);
    return true;
}

void VoiceChat::workerTaskEntry(void *arg) {
    static_cast<VoiceChat *>(arg)->runWorkerLoop();
    vTaskDelete(nullptr);
}

void VoiceChat::runWorkerLoop() {
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const WorkerMode mode = workerMode_;
        workerMode_ = WorkerMode::NONE;
        if (mode == WorkerMode::CHAT) {
            runWorker();
        } else if (mode == WorkerMode::SPEAK_ONLY) {
            runSpeakOnly();
        }
        processing_ = false;
    }
}

void VoiceChat::runSpeakOnly() {
    speakReplyIfReady(pendingSpeakText_, true, pendingSpeakIsError_);
    pendingSpeakText_.clear();
    pendingSpeakIsError_ = false;
    if (!abortRequested_) {
        postEvent(ChatEventType::DONE);
    }
    processing_ = false;
}

void VoiceChat::speakReplyIfReady(const std::string &text, bool syncText, bool isError) {
    if (abortRequested_ || text.empty()) {
        return;
    }
    if (tts_ == nullptr || (!isError && !tts_->isConfigured()) ||
        (isError && !tts_->isLocalReady() && !tts_->isConfigured())) {
        if (syncText && (isError || !settings_.llmStream)) {
            postEvent(ChatEventType::ASSISTANT_MESSAGE, text);
        }
        return;
    }

    struct SyncCtx {
        VoiceChat *self;
        bool anySent;
    };
    SyncCtx syncCtx = {this, false};
    auto onDelta = [](const std::string &delta, void *arg) {
        auto *c = static_cast<SyncCtx *>(arg);
        if (!c->self->abortRequested_) {
            c->anySent = true;
            c->self->postDeltaChunked(delta);
        }
    };

    postEvent(ChatEventType::STATUS, isError ? "报错中..." : "播报中...");
    playbackActive_ = true;
    std::string ttsErr;
    const bool ok = isError
                        ? tts_->speakLocalAlert(
                              text,
                              syncText ? static_cast<TtsTextDeltaCallback>(onDelta) : nullptr,
                              syncText ? &syncCtx : nullptr)
                        : tts_->speak(
                              text, ttsErr,
                              syncText ? static_cast<TtsTextDeltaCallback>(onDelta) : nullptr,
                              syncText ? &syncCtx : nullptr);

    if (!ok && !abortRequested_) {
        if (!ttsErr.empty()) {
            Serial.printf("[TTS] Speak failed: %s\n", ttsErr.c_str());
        }
        if (syncText && !syncCtx.anySent) {
            postEvent(ChatEventType::ASSISTANT_MESSAGE, text);
        }
    }
    if (!abortRequested_) {
        vTaskDelay(pdMS_TO_TICKS(80));
    }
    playbackActive_ = false;
}

void VoiceChat::reportError(const std::string &msg) {
    Serial.printf("[ERROR] %s\n", msg.c_str());
    speakReplyIfReady(msg, true, true);
}

bool VoiceChat::pollEvent(ChatEvent &out) {
    if (eventQueue_ == nullptr) {
        return false;
    }
    return xQueueReceive(eventQueue_, &out, 0) == pdTRUE;
}

void VoiceChat::postEvent(ChatEventType type, const std::string &text) {
    if (eventQueue_ == nullptr || (abortRequested_ && type != ChatEventType::USER_DRAFT)) {
        return;
    }
    ChatEvent evt = {};
    evt.type = type;
    if (!text.empty()) {
        strncpy(evt.text, text.c_str(), sizeof(evt.text) - 1);
    }
    xQueueSend(eventQueue_, &evt, pdMS_TO_TICKS(100));
}

void VoiceChat::postDeltaChunked(const std::string &chunk) {
    size_t pos = 0;
    const size_t total = chunk.size();
    while (pos < total) {
        size_t step = total - pos;
        if (step > 200) {
            step = 200;
            while (step > 1 && (static_cast<unsigned char>(chunk[pos + step]) & 0xC0) == 0x80) {
                --step;
            }
        }
        postEvent(ChatEventType::ASSISTANT_DELTA, chunk.substr(pos, step));
        pos += step;
    }
}

void VoiceChat::finalizeAssistantReply(const std::string &userText, std::string &reply) {
    reply = trimWhitespace(reply);
    if (phone_ != nullptr && phone_->isEnabled() && reply.find("<<PHONE:") != std::string::npos) {
        postEvent(ChatEventType::STATUS, "执行中...");
        bool allOk = true;
        std::string actionErr;
        phone_->extractAndExecute(reply, allOk, actionErr);
        if (abortRequested_) {
            return;
        }
        if (!allOk && !actionErr.empty()) {
            reportError(actionErr);
            return;
        }
    }

    const std::string finalReply = reply.empty() ? "好的，已完成" : reply;
    pushHistory(userText, finalReply);

    if (tts_ == nullptr || !tts_->isConfigured()) {
        postEvent(ChatEventType::ASSISTANT_MESSAGE, finalReply);
    } else {
        speakReplyIfReady(finalReply, true);
    }
}

void VoiceChat::runDirectAudioTurn(const char *fallbackErrMsg) {
    postEvent(ChatEventType::STATUS, "思考中...");
    std::string userText;
    std::string reply;
    std::string errMsg;
    if (!queryLLMDirectAudio(userText, reply, errMsg)) {
        if (!abortRequested_ && reply.empty()) {
            if (fallbackErrMsg && fallbackErrMsg[0] != '\0') {
                reportError(fallbackErrMsg);
            } else {
                reportError(errMsg.empty() ? "大模型响应失败，请稍后再试" : errMsg);
            }
        }
    } else if (!abortRequested_) {
        Serial.printf("[DirectAudio] U=\"%s\" | AI=\"%s\"\n", userText.c_str(), reply.c_str());
        if (!userText.empty() && (tts_ == nullptr || !tts_->isConfigured())) {
            postEvent(ChatEventType::USER_MESSAGE, userText);
        }
        finalizeAssistantReply(userText, reply);
    }
    if (!abortRequested_) {
        postEvent(ChatEventType::DONE);
    }
    processing_ = false;
}

void VoiceChat::runWorker() {
    const uint32_t recMs = static_cast<uint32_t>((recordedSamples_ * 1000ULL) / settings_.sampleRate);
    Serial.printf("[VAD] Done | floor=%.1f dB | peak=%.1f dB | rec=%lu ms\n",
                  noiseFloorDb_, speechPeakDb_, static_cast<unsigned long>(recMs));

    const uint32_t waitStart = millis();
    while (liveSttBusy_ && !abortRequested_ && (millis() - waitStart) < 8000) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (abortRequested_) {
        processing_ = false;
        return;
    }

    if (!hasApiConfig()) {
        reportError("请先在配置文件中填写无线网和接口密钥");
        postEvent(ChatEventType::DONE);
        processing_ = false;
        return;
    }

    if (!isWiFiConnected()) {
        reportError("网络未连接，请检查无线网络配置");
        postEvent(ChatEventType::DONE);
        processing_ = false;
        return;
    }

    const bool sttLimited = isSttRateLimited(millis());
    const bool primarySttVolc = useVolcStt();
    const bool primarySttReady = primarySttVolc ? hasVolcSttConfig() : hasDefaultSttConfig();
    const bool hasAltCloudStt = primarySttVolc ? hasDefaultSttConfig() : hasVolcSttConfig();
    const bool useLocalDirectly = hasLocalSttConfig() && (sttLimited || !primarySttReady);
    const bool useAltCloudDirectly = !useLocalDirectly && sttLimited && hasAltCloudStt;

    if (settings_.directAudio || (sttLimited && !hasLocalSttConfig() && !hasAltCloudStt)) {
        runDirectAudioTurn(sttLimited ? "语音识别请求超限，请稍后再试" : nullptr);
        return;
    }

    std::string errMsg;
    const size_t totalSamples = recordedSamples_;
    const size_t freshThreshold = (settings_.sampleRate * 250) / 1000;
    std::string userText = liveTranscript_;

    if (userText.empty() || totalSamples > lastTranscribedSamples_ + freshThreshold) {
        postEvent(ChatEventType::STATUS, "识别中...");
        const uint32_t tStt = millis();
        std::string finalText;
        int httpCode = 0;

        if (useLocalDirectly) {
            if (transcribeSlice(totalSamples, finalText, errMsg, true, &httpCode)) {
                finalText = trimWhitespace(finalText);
                if (!finalText.empty() && !isHallucination(finalText)) {
                    userText = finalText;
                }
                Serial.printf("[LocalSTT] (%lu ms) %s\n",
                              static_cast<unsigned long>(millis() - tStt), userText.c_str());
            } else if (hasAltCloudStt) {
                std::string altErr;
                int altCode = 0;
                const bool altOk = primarySttVolc
                                       ? transcribeSlice(totalSamples, finalText, altErr, false, &altCode)
                                       : transcribeSliceVolcengine(totalSamples, finalText, altErr, &altCode);
                if (altOk) {
                    finalText = trimWhitespace(finalText);
                    if (!finalText.empty() && !isHallucination(finalText)) {
                        userText = finalText;
                    }
                    Serial.printf("[AltSTT] (%lu ms) %s\n",
                                  static_cast<unsigned long>(millis() - tStt), userText.c_str());
                } else if (userText.empty()) {
                    runDirectAudioTurn("本地语音识别未连接，请稍后再试");
                    return;
                }
            } else if (userText.empty()) {
                Serial.println("[LocalSTT] Unreachable, cascading to Direct Audio LLM");
                runDirectAudioTurn("本地语音识别未连接，请稍后再试");
                return;
            }
        } else if (useAltCloudDirectly) {
            const bool altOk = primarySttVolc
                                   ? transcribeSlice(totalSamples, finalText, errMsg, false, &httpCode)
                                   : transcribeSliceVolcengine(totalSamples, finalText, errMsg, &httpCode);
            if (altOk) {
                finalText = trimWhitespace(finalText);
                if (!finalText.empty() && !isHallucination(finalText)) {
                    userText = finalText;
                }
                Serial.printf("[AltSTT] (%lu ms) %s\n",
                              static_cast<unsigned long>(millis() - tStt), userText.c_str());
            } else if (userText.empty()) {
                runDirectAudioTurn("语音识别请求超限，请稍后再试");
                return;
            }
        } else if (transcribePrimary(totalSamples, finalText, errMsg, &httpCode)) {
            finalText = trimWhitespace(finalText);
            if (!finalText.empty() && !isHallucination(finalText)) {
                userText = finalText;
            }
            Serial.printf("[STT:%s] (%lu ms) %s\n",
                          primarySttVolc ? "Volc" : "OpenAI",
                          static_cast<unsigned long>(millis() - tStt), userText.c_str());
        } else if (httpCode == 429 && settings_.stt429Fallback) {
            // Immediate same-turn recovery from HTTP 429: LOCAL_STT -> Alternate Cloud STT -> Direct Audio
            bool recovered = false;
            if (hasLocalSttConfig()) {
                std::string localErr;
                int localCode = 0;
                const uint32_t tLocal = millis();
                if (transcribeSlice(totalSamples, finalText, localErr, true, &localCode)) {
                    finalText = trimWhitespace(finalText);
                    if (!finalText.empty() && !isHallucination(finalText)) {
                        userText = finalText;
                    }
                    Serial.printf("[LocalSTT-429] (%lu ms) %s\n",
                                  static_cast<unsigned long>(millis() - tLocal), userText.c_str());
                    recovered = true;
                }
            }
            if (!recovered && hasAltCloudStt) {
                std::string altErr;
                int altCode = 0;
                const uint32_t tAlt = millis();
                const bool altOk = primarySttVolc
                                       ? transcribeSlice(totalSamples, finalText, altErr, false, &altCode)
                                       : transcribeSliceVolcengine(totalSamples, finalText, altErr, &altCode);
                if (altOk) {
                    finalText = trimWhitespace(finalText);
                    if (!finalText.empty() && !isHallucination(finalText)) {
                        userText = finalText;
                    }
                    Serial.printf("[AltSTT-429] (%lu ms) %s\n",
                                  static_cast<unsigned long>(millis() - tAlt), userText.c_str());
                    recovered = true;
                }
            }
            if (!recovered) {
                runDirectAudioTurn("语音识别请求超限，请稍后再试");
                return;
            }
        } else if (userText.empty()) {
            reportError(errMsg.empty() ? "语音识别失败，请再说一次" : errMsg);
            postEvent(ChatEventType::DONE);
            processing_ = false;
            return;
        }
    } else {
        Serial.printf("[STT] Reused live transcript (0 ms): %s\n", userText.c_str());
    }

    if (abortRequested_) {
        processing_ = false;
        return;
    }

    if (userText.empty()) {
        reportError("没听清，请再说一次");
        postEvent(ChatEventType::DONE);
        processing_ = false;
        return;
    }

    postEvent(ChatEventType::USER_MESSAGE, userText);
    postEvent(ChatEventType::STATUS, "思考中...");

    std::string reply;
    if (!queryLLM(userText, reply, errMsg)) {
        if (abortRequested_) {
            processing_ = false;
            return;
        }
        if (reply.empty()) {
            reportError(errMsg.empty() ? "大模型响应失败，请稍后再试" : errMsg);
        }
        postEvent(ChatEventType::DONE);
        processing_ = false;
        return;
    }

    if (abortRequested_) {
        processing_ = false;
        return;
    }

    reply = trimWhitespace(reply);
    Serial.printf("[LLM] %s\n", reply.c_str());
    finalizeAssistantReply(userText, reply);
    if (!abortRequested_) {
        postEvent(ChatEventType::DONE);
    }
    processing_ = false;
}

void VoiceChat::writeWavHeader(uint8_t *dst, uint32_t sampleRate, uint32_t pcmBytes) {
    const uint32_t chunkSize = 36 + pcmBytes;
    const uint32_t byteRate = sampleRate * 2;
    const uint16_t audioFormat = 1;
    const uint16_t numChannels = 1;
    const uint16_t blockAlign = 2;
    const uint16_t bitsPerSample = 16;
    const uint32_t subchunk1Size = 16;

    memcpy(dst + 0, "RIFF", 4);
    memcpy(dst + 4, &chunkSize, 4);
    memcpy(dst + 8, "WAVE", 4);
    memcpy(dst + 12, "fmt ", 4);
    memcpy(dst + 16, &subchunk1Size, 4);
    memcpy(dst + 20, &audioFormat, 2);
    memcpy(dst + 22, &numChannels, 2);
    memcpy(dst + 24, &sampleRate, 4);
    memcpy(dst + 28, &byteRate, 4);
    memcpy(dst + 32, &blockAlign, 2);
    memcpy(dst + 34, &bitsPerSample, 2);
    memcpy(dst + 36, "data", 4);
    memcpy(dst + 40, &pcmBytes, 4);
}

uint8_t *VoiceChat::buildWavPsram(size_t sampleCount, size_t &outWavBytes, uint32_t &outSampleRate) const {
    if (sampleCount == 0 || pcmBuf_ == nullptr) {
        return nullptr;
    }
    if (sampleCount > maxSamples_) {
        sampleCount = maxSamples_;
    }

    const bool downsample2x = (settings_.sampleRate == 16000 && settings_.uploadSampleRate == 8000);
    const size_t dstSamples = downsample2x ? (sampleCount / 2) : sampleCount;
    if (dstSamples == 0) {
        return nullptr;
    }
    outSampleRate = downsample2x ? 8000 : settings_.sampleRate;
    const uint32_t pcmBytes = static_cast<uint32_t>(dstSamples * sizeof(int16_t));
    outWavBytes = 44 + pcmBytes;

    uint8_t *wav = static_cast<uint8_t *>(
        heap_caps_malloc(outWavBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (wav == nullptr) {
        return nullptr;
    }

    // Gentle peak normalization toward -3 dBFS (capped at 3.5x so quiet noise is never over-boosted)
    int32_t maxAbs = 0;
    for (size_t i = 0; i < sampleCount; ++i) {
        int32_t v = pcmBuf_[i];
        if (v < 0) v = -v;
        if (v > maxAbs) maxAbs = v;
    }
    float normGain = 1.0f;
    if (maxAbs > 400 && maxAbs < 23000) {
        normGain = 23000.0f / static_cast<float>(maxAbs);
        if (normGain > 3.5f) normGain = 3.5f;
    }

    writeWavHeader(wav, outSampleRate, pcmBytes);
    int16_t *dstPcm = reinterpret_cast<int16_t *>(wav + 44);
    if (downsample2x) {
        for (size_t i = 0; i < dstSamples; ++i) {
            float avg = 0.5f * (static_cast<float>(pcmBuf_[i * 2]) + static_cast<float>(pcmBuf_[i * 2 + 1]));
            int32_t s = static_cast<int32_t>(avg * normGain);
            if (s > 32767) s = 32767;
            else if (s < -32768) s = -32768;
            dstPcm[i] = static_cast<int16_t>(s);
        }
    } else if (normGain > 1.05f) {
        for (size_t i = 0; i < dstSamples; ++i) {
            int32_t s = static_cast<int32_t>(static_cast<float>(pcmBuf_[i]) * normGain);
            if (s > 32767) s = 32767;
            else if (s < -32768) s = -32768;
            dstPcm[i] = static_cast<int16_t>(s);
        }
    } else {
        memcpy(dstPcm, pcmBuf_, pcmBytes);
    }
    return wav;
}

bool VoiceChat::transcribePrimary(size_t sampleCount, std::string &outText, std::string &outErr,
                                  int *outHttpCode) {
    if (useVolcStt()) {
        return transcribeSliceVolcengine(sampleCount, outText, outErr, outHttpCode);
    }
    return transcribeSlice(sampleCount, outText, outErr, false, outHttpCode);
}

bool VoiceChat::transcribeSliceVolcengine(size_t sampleCount, std::string &outText,
                                          std::string &outErr, int *outHttpCode) {
    if (outHttpCode != nullptr) {
        *outHttpCode = 0;
    }
    const char *url = SECRET_VOLC_STT_API_URL;
    const char *appId = isNonEmpty(SECRET_VOLC_STT_APP_ID) ? SECRET_VOLC_STT_APP_ID : SECRET_VOLC_APP_ID;
    const char *token =
        isNonEmpty(SECRET_VOLC_STT_ACCESS_TOKEN) ? SECRET_VOLC_STT_ACCESS_TOKEN : SECRET_VOLC_ACCESS_TOKEN;
    const char *resourceId =
        isNonEmpty(SECRET_VOLC_STT_RESOURCE_ID) ? SECRET_VOLC_STT_RESOURCE_ID : "volc.bigasr.auc_turbo";

    if (!isNonEmpty(url) || !isNonEmpty(appId) || !isNonEmpty(token)) {
        outErr = "未配置火山语音识别凭证";
        return false;
    }

    size_t wavBytes = 0;
    uint32_t wavRate = 16000;
    uint8_t *wav = buildWavPsram(sampleCount, wavBytes, wavRate);
    if (wav == nullptr) {
        outErr = "未录到有效声音";
        return false;
    }

    const size_t b64Cap = ((wavBytes + 2) / 3) * 4 + 4;
    unsigned char *b64 = static_cast<unsigned char *>(
        heap_caps_malloc(b64Cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (b64 == nullptr) {
        heap_caps_free(wav);
        outErr = "内存不足";
        return false;
    }

    size_t b64Len = 0;
    const int rc = mbedtls_base64_encode(b64, b64Cap, &b64Len, wav, wavBytes);
    heap_caps_free(wav);
    if (rc != 0) {
        heap_caps_free(b64);
        outErr = "音频编码失败";
        return false;
    }
    b64[b64Len] = '\0';

    // Assemble JSON payload directly in PSRAM to avoid duplicating large base64 strings on internal heap
    static constexpr const char *kPrefix =
        "{\"user\":{\"uid\":\"pocketai_esp32s3\"},\"audio\":{\"format\":\"wav\",\"data\":\"";
    static constexpr const char *kSuffix =
        "\"},\"request\":{\"model_name\":\"bigmodel\",\"enable_itn\":true,\"enable_punc\":true}}";
    const size_t prefixLen = strlen(kPrefix);
    const size_t suffixLen = strlen(kSuffix);
    const size_t bodyLen = prefixLen + b64Len + suffixLen;

    uint8_t *body = static_cast<uint8_t *>(
        heap_caps_malloc(bodyLen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (body == nullptr) {
        heap_caps_free(b64);
        outErr = "内存不足";
        return false;
    }
    memcpy(body, kPrefix, prefixLen);
    memcpy(body + prefixLen, b64, b64Len);
    memcpy(body + prefixLen + b64Len, kSuffix, suffixLen);
    heap_caps_free(b64);

    HTTPClient http;
    WiFiClient plainClient;
    WiFiClientSecure tlsClient;
    const char *headerKeys[] = {"X-Api-Status-Code", "X-Api-Message"};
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
        heap_caps_free(body);
        outErr = "无法连接火山语音识别服务";
        return false;
    }

    const std::string reqId = generateUuidV4();
    http.collectHeaders(headerKeys, 2);
    http.setConnectTimeout(10000);
    http.setTimeout(settings_.httpTimeoutMs);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Api-App-Key", appId);
    http.addHeader("X-Api-Access-Key", token);
    http.addHeader("X-Api-Resource-Id", resourceId);
    http.addHeader("X-Api-Request-Id", reqId.c_str());
    http.addHeader("X-Api-Sequence", "-1");

    const int code = http.POST(body, bodyLen);
    heap_caps_free(body);
    if (outHttpCode != nullptr) {
        *outHttpCode = code;
    }

    if (code <= 0) {
        Serial.printf("[VolcSTT] HTTP error: %s\n", http.errorToString(code).c_str());
        http.end();
        outErr = "语音识别网络超时，请再说一次";
        return false;
    }

    const String apiStatus = http.header("X-Api-Status-Code");
    const String apiMsg = http.header("X-Api-Message");
    const String resp = http.getString();
    http.end();

    if (code < 200 || code >= 300) {
        Serial.printf("[VolcSTT] HTTP %d | status=%s | msg=%s | body=%s\n",
                      code, apiStatus.c_str(), apiMsg.c_str(), resp.c_str());
        if (code == 429) {
            markSttRateLimited(millis());
        }
        outErr = "语音识别接口错误，错误码 " + std::to_string(code);
        return false;
    }

    if (apiStatus.length() > 0 && apiStatus != "20000000") {
        Serial.printf("[VolcSTT] API status=%s | msg=%s | body=%s\n",
                      apiStatus.c_str(), apiMsg.c_str(), resp.c_str());
        if (apiStatus == "45000030" || apiStatus == "45000292") {
            if (outHttpCode != nullptr) *outHttpCode = 429;
            markSttRateLimited(millis());
        }
        outErr = "语音识别服务异常，请稍后再试";
        return false;
    }

    cJSON *root = cJSON_Parse(resp.c_str());
    if (root == nullptr) {
        outErr = "语音识别结果解析失败";
        return false;
    }

    const cJSON *result = cJSON_GetObjectItemCaseSensitive(root, "result");
    const cJSON *txt = result ? cJSON_GetObjectItemCaseSensitive(result, "text") : nullptr;
    if (!txt) {
        txt = cJSON_GetObjectItemCaseSensitive(root, "text");
    }
    if (txt && cJSON_IsString(txt) && txt->valuestring) {
        outText = txt->valuestring;
    }
    cJSON_Delete(root);
    return true;
}

bool VoiceChat::transcribeSlice(size_t sampleCount, std::string &outText, std::string &outErr,
                                bool useLocalEndpoint, int *outHttpCode) {
    if (outHttpCode != nullptr) {
        *outHttpCode = 0;
    }
    const char *sttUrl = useLocalEndpoint ? SECRET_LOCAL_STT_API_URL : SECRET_STT_API_URL;
    const char *sttKey = useLocalEndpoint ? SECRET_LOCAL_STT_API_KEY : SECRET_STT_API_KEY;
    const char *sttModel = useLocalEndpoint
                               ? (isNonEmpty(SECRET_LOCAL_STT_MODEL) ? SECRET_LOCAL_STT_MODEL : "whisper-1")
                               : SECRET_STT_MODEL;
    if (!isNonEmpty(sttUrl)) {
        outErr = "未配置语音识别接口地址";
        return false;
    }

    size_t wavBytes = 0;
    uint32_t wavRate = 16000;
    uint8_t *wav = buildWavPsram(sampleCount, wavBytes, wavRate);
    if (wav == nullptr) {
        outErr = "未录到有效声音";
        return false;
    }

    const std::string boundary = "----PocketAIBoundary7e4a";
    std::string head;
    head += "--" + boundary + "\r\n";
    head += "Content-Disposition: form-data; name=\"model\"\r\n\r\n";
    head += std::string(sttModel) + "\r\n";
    if (!settings_.sttLanguage.empty()) {
        head += "--" + boundary + "\r\n";
        head += "Content-Disposition: form-data; name=\"language\"\r\n\r\n";
        head += settings_.sttLanguage + "\r\n";
        if (settings_.sttLanguage == "zh") {
            head += "--" + boundary + "\r\n";
            head += "Content-Disposition: form-data; name=\"prompt\"\r\n\r\n";
            head += "以下是普通话的句子。\r\n";
        }
    }
    head += "--" + boundary + "\r\n";
    head += "Content-Disposition: form-data; name=\"temperature\"\r\n\r\n0\r\n";
    head += "--" + boundary + "\r\n";
    head += "Content-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n";
    head += "Content-Type: audio/wav\r\n\r\n";

    const std::string tail = "\r\n--" + boundary + "--\r\n";
    const size_t totalLen = head.size() + wavBytes + tail.size();

    uint8_t *body = static_cast<uint8_t *>(
        heap_caps_malloc(totalLen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (body == nullptr) {
        heap_caps_free(wav);
        outErr = "内存不足";
        return false;
    }

    memcpy(body, head.data(), head.size());
    memcpy(body + head.size(), wav, wavBytes);
    memcpy(body + head.size() + wavBytes, tail.data(), tail.size());
    heap_caps_free(wav);

    HTTPClient http;
    WiFiClient plainClient;
    WiFiClientSecure tlsClient;
    bool begun = false;
    if (isHttps(sttUrl)) {
        tlsClient.setInsecure();
        tlsClient.setTimeout(settings_.httpTimeoutMs);
        tlsClient.setHandshakeTimeout(12);
        begun = http.begin(tlsClient, sttUrl);
    } else {
        begun = http.begin(plainClient, sttUrl);
    }

    if (!begun) {
        heap_caps_free(body);
        outErr = "无法连接语音识别服务";
        return false;
    }

    http.setConnectTimeout(useLocalEndpoint ? 4000 : 10000);
    http.setTimeout(settings_.httpTimeoutMs);
    if (isNonEmpty(sttKey)) {
        http.addHeader("Authorization", String("Bearer ") + sttKey);
    }
    http.addHeader("Content-Type", String("multipart/form-data; boundary=") + boundary.c_str());

    const int code = http.POST(body, totalLen);
    heap_caps_free(body);
    if (outHttpCode != nullptr) {
        *outHttpCode = code;
    }

    if (code <= 0) {
        Serial.printf("[%s] HTTP error: %s\n",
                      useLocalEndpoint ? "LocalSTT" : "STT",
                      http.errorToString(code).c_str());
        http.end();
        outErr = "语音识别网络超时，请再说一次";
        return false;
    }

    const String resp = http.getString();
    http.end();

    if (code < 200 || code >= 300) {
        Serial.printf("[%s] HTTP %d: %s\n",
                      useLocalEndpoint ? "LocalSTT" : "STT", code, resp.c_str());
        if (!useLocalEndpoint && code == 429) {
            markSttRateLimited(millis());
        }
        outErr = "语音识别接口错误，错误码 " + std::to_string(code);
        return false;
    }

    cJSON *root = cJSON_Parse(resp.c_str());
    if (root == nullptr) {
        outErr = "语音识别结果解析失败";
        return false;
    }

    const cJSON *txt = cJSON_GetObjectItemCaseSensitive(root, "text");
    if (txt && cJSON_IsString(txt) && txt->valuestring) {
        outText = txt->valuestring;
    }
    cJSON_Delete(root);
    return true;
}

void VoiceChat::feedAssistantContent(const std::string &chunk, StreamContext &ctx) {
    if (chunk.empty()) {
        return;
    }

    if (ctx.firstToken) {
        ctx.firstToken = false;
        Serial.printf("[LLM] TTFT=%lu ms\n", static_cast<unsigned long>(millis() - ctx.startMs));
        postEvent(ChatEventType::STATUS, "回复中...");
    }

    if (!ctx.directAudio || ctx.parsedHeader) {
        ctx.assistantReply += chunk;
        if (!ctx.deferDisplay) {
            postDeltaChunked(chunk);
        }
        return;
    }

    ctx.headerBuf += chunk;

    const size_t nl = ctx.headerBuf.find('\n');
    if (nl != std::string::npos) {
        std::string line1 = trimWhitespace(ctx.headerBuf.substr(0, nl));
        std::string rest = ctx.headerBuf.substr(nl + 1);
        ctx.headerBuf.clear();
        ctx.parsedHeader = true;

        bool hasPrefix = false;
        std::string transcript;
        if (line1.size() >= 2 && (line1[0] == 'U' || line1[0] == 'u') && line1[1] == ':') {
            hasPrefix = true;
            transcript = trimWhitespace(line1.substr(2));
        } else if (line1.size() >= 4 && (line1[0] == 'U' || line1[0] == 'u') &&
                   line1.compare(1, 3, "：") == 0) {
            hasPrefix = true;
            transcript = trimWhitespace(line1.substr(4));
        }

        if (hasPrefix) {
            ctx.userTranscript = transcript;
            if (!transcript.empty()) {
                postEvent(ChatEventType::USER_MESSAGE, transcript);
            }
            if (!rest.empty()) {
                ctx.assistantReply += rest;
                if (!ctx.deferDisplay) {
                    postDeltaChunked(rest);
                }
            }
        } else {
            std::string combined = line1;
            if (!rest.empty()) {
                combined += "\n" + rest;
            }
            ctx.assistantReply += combined;
            if (!ctx.deferDisplay) {
                postDeltaChunked(combined);
            }
        }
        return;
    }

    std::string trimmed = trimWhitespace(ctx.headerBuf);
    if (trimmed.size() >= 4 && trimmed[0] != 'U' && trimmed[0] != 'u') {
        ctx.parsedHeader = true;
        ctx.assistantReply += ctx.headerBuf;
        if (!ctx.deferDisplay) {
            postDeltaChunked(ctx.headerBuf);
        }
        ctx.headerBuf.clear();
    }
}

bool VoiceChat::handleSseLine(const std::string &line, StreamContext &ctx) {
    if (line.size() < 5 || line.compare(0, 5, "data:") != 0) {
        return true;
    }

    std::string data = trimWhitespace(line.substr(5));
    if (data.empty()) {
        return true;
    }
    if (data == "[DONE]") {
        return false;
    }

    cJSON *root = cJSON_Parse(data.c_str());
    if (root == nullptr) {
        return true;
    }

    const cJSON *choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
    if (choices && cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
        const cJSON *first = cJSON_GetArrayItem(choices, 0);
        const cJSON *delta = first ? cJSON_GetObjectItemCaseSensitive(first, "delta") : nullptr;
        const cJSON *content = delta ? cJSON_GetObjectItemCaseSensitive(delta, "content") : nullptr;
        if (content && cJSON_IsString(content) && content->valuestring && content->valuestring[0]) {
            feedAssistantContent(content->valuestring, ctx);
        }
    }
    cJSON_Delete(root);
    return true;
}

bool VoiceChat::readSseStream(NetworkClient &stream, bool isChunked, StreamContext &ctx) {
    std::string lineBuf;
    lineBuf.reserve(512);

    auto feedBytes = [&](const uint8_t *buf, size_t len) -> bool {
        for (size_t i = 0; i < len; ++i) {
            char c = static_cast<char>(buf[i]);
            if (c == '\r') continue;
            if (c == '\n') {
                if (!lineBuf.empty()) {
                    bool keepGoing = handleSseLine(lineBuf, ctx);
                    lineBuf.clear();
                    if (!keepGoing) return false;
                }
            } else if (lineBuf.size() < 4096) {
                lineBuf.push_back(c);
            }
        }
        return true;
    };

    const uint32_t deadline = millis() + settings_.httpTimeoutMs;
    uint8_t ioBuf[256];

    if (!isChunked) {
        while (millis() < deadline && !abortRequested_) {
            int avail = stream.available();
            if (avail > 0) {
                size_t toRead = avail > static_cast<int>(sizeof(ioBuf)) ? sizeof(ioBuf) : static_cast<size_t>(avail);
                int n = stream.read(ioBuf, toRead);
                if (n > 0 && !feedBytes(ioBuf, static_cast<size_t>(n))) {
                    break;
                }
            } else {
                if (!stream.connected()) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(2));
            }
        }
    } else {
        while (millis() < deadline && !abortRequested_) {
            std::string sizeLine;
            while (millis() < deadline && !abortRequested_) {
                if (stream.available() > 0) {
                    int ch = stream.read();
                    if (ch < 0) continue;
                    if (ch == '\n') break;
                    if (ch != '\r') sizeLine.push_back(static_cast<char>(ch));
                } else {
                    if (!stream.connected()) {
                        goto finish_stream;
                    }
                    vTaskDelay(pdMS_TO_TICKS(2));
                }
            }
            if (abortRequested_) goto finish_stream;
            sizeLine = trimWhitespace(sizeLine);
            if (sizeLine.empty()) continue;

            size_t semi = sizeLine.find(';');
            if (semi != std::string::npos) sizeLine.resize(semi);
            size_t chunkLen = strtoul(sizeLine.c_str(), nullptr, 16);
            if (chunkLen == 0) {
                break;
            }

            size_t remaining = chunkLen;
            while (remaining > 0 && millis() < deadline && !abortRequested_) {
                int avail = stream.available();
                if (avail > 0) {
                    size_t toRead = remaining < sizeof(ioBuf) ? remaining : sizeof(ioBuf);
                    if (static_cast<size_t>(avail) < toRead) toRead = static_cast<size_t>(avail);
                    int n = stream.read(ioBuf, toRead);
                    if (n > 0) {
                        remaining -= static_cast<size_t>(n);
                        if (!feedBytes(ioBuf, static_cast<size_t>(n))) {
                            goto finish_stream;
                        }
                    }
                } else {
                    if (!stream.connected()) {
                        goto finish_stream;
                    }
                    vTaskDelay(pdMS_TO_TICKS(2));
                }
            }

            uint8_t crlf = 0;
            while (crlf < 2 && millis() < deadline && !abortRequested_) {
                if (stream.available() > 0) {
                    int ch = stream.read();
                    if (ch == '\n') break;
                    ++crlf;
                } else {
                    vTaskDelay(pdMS_TO_TICKS(1));
                }
            }
        }
    }

finish_stream:
    if (!lineBuf.empty()) {
        handleSseLine(lineBuf, ctx);
    }
    if (ctx.directAudio && !ctx.parsedHeader && !ctx.headerBuf.empty()) {
        std::string fallback = trimWhitespace(ctx.headerBuf);
        ctx.headerBuf.clear();
        if (!fallback.empty()) {
            ctx.assistantReply += fallback;
            postDeltaChunked(fallback);
        }
    }
    return !ctx.assistantReply.empty();
}

bool VoiceChat::executeLlmPost(const char *url, const char *apiKey, const char *payload,
                               size_t payloadLen, StreamContext &ctx, std::string &outErr,
                               int *outHttpCode, std::string *outErrorBody) {
    if (outHttpCode != nullptr) *outHttpCode = 0;
    if (outErrorBody != nullptr) outErrorBody->clear();

    if (!isNonEmpty(url) || !isNonEmpty(apiKey)) {
        outErr = "未配置大模型接口密钥";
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
        outErr = "无法连接大模型服务";
        return false;
    }

    http.collectHeaders(headerKeys, 1);
    http.setConnectTimeout(10000);
    http.setAcceptEncoding("identity");
    http.setTimeout(settings_.httpTimeoutMs);
    http.addHeader("Authorization", String("Bearer ") + apiKey);
    http.addHeader("Content-Type", "application/json");
    if (settings_.llmStream) {
        http.addHeader("Accept", "text/event-stream");
    }

    const int code = http.POST(reinterpret_cast<uint8_t *>(const_cast<char *>(payload)), payloadLen);
    if (outHttpCode != nullptr) *outHttpCode = code;

    if (code <= 0) {
        Serial.printf("[LLM] HTTP error: %s\n", http.errorToString(code).c_str());
        http.end();
        outErr = "大模型网络超时，请稍后再试";
        return false;
    }

    if (code < 200 || code >= 300) {
        const String resp = http.getString();
        Serial.printf("[LLM] HTTP %d: %s\n", code, resp.c_str());
        if (outErrorBody != nullptr) *outErrorBody = resp.c_str();
        http.end();
        outErr = "大模型接口错误，错误码 " + std::to_string(code);
        return false;
    }

    bool ok = false;
    if (settings_.llmStream) {
        String te = http.header("Transfer-Encoding");
        te.toLowerCase();
        const bool isChunked = (te.indexOf("chunked") >= 0) || (http.getSize() < 0);
        NetworkClient *stream = http.getStreamPtr();
        if (stream != nullptr) {
            ok = readSseStream(*stream, isChunked, ctx);
        }
        http.end();
        Serial.printf("[LLM] Stream total=%lu ms\n", static_cast<unsigned long>(millis() - ctx.startMs));
    } else {
        const String resp = http.getString();
        http.end();
        cJSON *root = cJSON_Parse(resp.c_str());
        if (root != nullptr) {
            const cJSON *choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
            if (choices && cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
                const cJSON *first = cJSON_GetArrayItem(choices, 0);
                const cJSON *msg = first ? cJSON_GetObjectItemCaseSensitive(first, "message") : nullptr;
                const cJSON *content = msg ? cJSON_GetObjectItemCaseSensitive(msg, "content") : nullptr;
                if (content && cJSON_IsString(content) && content->valuestring) {
                    feedAssistantContent(content->valuestring, ctx);
                    ok = !ctx.assistantReply.empty();
                }
            }
            cJSON_Delete(root);
        }
    }

    if (!ok) {
        outErr = "抱歉，没有收到大模型回复";
    }
    return ok;
}

void VoiceChat::pushHistory(const std::string &userText, const std::string &reply) {
    if (userText.empty() || reply.empty()) {
        return;
    }
    history_.push_back({"user", userText});
    history_.push_back({"assistant", reply});
    const size_t maxEntries = static_cast<size_t>(settings_.maxHistoryTurns > 0 ? settings_.maxHistoryTurns * 2 : 12);
    while (history_.size() > maxEntries) {
        history_.erase(history_.begin(), history_.begin() + 2);
    }
}

bool VoiceChat::queryLLMDirectAudio(std::string &outUserText, std::string &outReply, std::string &outErr) {
    size_t wavBytes = 0;
    uint32_t wavRate = 16000;
    uint8_t *wav = buildWavPsram(recordedSamples_, wavBytes, wavRate);
    if (wav == nullptr) {
        outErr = "未录到有效声音";
        return false;
    }

    const size_t b64Cap = ((wavBytes + 2) / 3) * 4 + 4;
    unsigned char *b64 = static_cast<unsigned char *>(
        heap_caps_malloc(b64Cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (b64 == nullptr) {
        heap_caps_free(wav);
        outErr = "内存不足";
        return false;
    }

    size_t b64Len = 0;
    int rc = mbedtls_base64_encode(b64, b64Cap, &b64Len, wav, wavBytes);
    heap_caps_free(wav);
    if (rc != 0) {
        heap_caps_free(b64);
        outErr = "音频编码失败";
        return false;
    }
    b64[b64Len] = '\0';

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "model", SECRET_LLM_MODEL);
    if (settings_.llmStream) {
        cJSON_AddBoolToObject(req, "stream", true);
    }
    if (settings_.llmDisableThinking &&
        urlContains(SECRET_LLM_API_URL, "generativelanguage.googleapis.com")) {
        cJSON *extra = cJSON_AddObjectToObject(req, "extra_body");
        cJSON *google = cJSON_AddObjectToObject(extra, "google");
        cJSON *tcfg = cJSON_AddObjectToObject(google, "thinking_config");
        cJSON_AddNumberToObject(tcfg, "thinking_budget", 0);
    }

    cJSON *messages = cJSON_AddArrayToObject(req, "messages");
    std::string sysPrompt = settings_.systemPrompt;
    if (phone_ != nullptr && phone_->isEnabled()) {
        sysPrompt += phone_->buildPromptAppendix();
    }
    sysPrompt += " 收到语音时，先在第一行严格输出「U:用户原话转写」，换行后再直接输出小智的简洁回复；如果没听清则第一行输出「U:」，第二行提示没听清。";
    cJSON *sysMsg = cJSON_CreateObject();
    cJSON_AddStringToObject(sysMsg, "role", "system");
    cJSON_AddStringToObject(sysMsg, "content", sysPrompt.c_str());
    cJSON_AddItemToArray(messages, sysMsg);

    for (const auto &turn : history_) {
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "role", turn.role.c_str());
        cJSON_AddStringToObject(m, "content", turn.content.c_str());
        cJSON_AddItemToArray(messages, m);
    }

    cJSON *usrMsg = cJSON_CreateObject();
    cJSON_AddStringToObject(usrMsg, "role", "user");
    cJSON *parts = cJSON_AddArrayToObject(usrMsg, "content");
    cJSON *audioPart = cJSON_CreateObject();
    cJSON_AddStringToObject(audioPart, "type", "input_audio");
    cJSON *audioObj = cJSON_AddObjectToObject(audioPart, "input_audio");
    cJSON_AddStringToObject(audioObj, "data", reinterpret_cast<const char *>(b64));
    cJSON_AddStringToObject(audioObj, "format", "wav");
    cJSON_AddItemToArray(parts, audioPart);
    cJSON_AddItemToArray(messages, usrMsg);
    heap_caps_free(b64);

    char *payload = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (payload == nullptr) {
        outErr = "请求构造失败";
        return false;
    }

    StreamContext ctx;
    ctx.directAudio = true;
    ctx.deferDisplay = (tts_ != nullptr && tts_->isConfigured()) || (phone_ != nullptr && phone_->isEnabled());
    ctx.startMs = millis();
    const bool ok = executeLlmPost(SECRET_LLM_API_URL, SECRET_LLM_API_KEY, payload, strlen(payload),
                                   ctx, outErr);
    cJSON_free(payload);

    outUserText = trimWhitespace(ctx.userTranscript);
    outReply = trimWhitespace(ctx.assistantReply);
    return ok;
}

bool VoiceChat::queryLLM(const std::string &userText, std::string &outReply, std::string &outErr) {
    const bool isVolc = useVolcLlm();
    const char *llmUrl = isVolc ? SECRET_VOLC_LLM_API_URL : SECRET_LLM_API_URL;
    const char *llmKey = isVolc ? SECRET_VOLC_LLM_API_KEY : SECRET_LLM_API_KEY;
    const char *llmModel = isVolc ? SECRET_VOLC_LLM_MODEL : SECRET_LLM_MODEL;

    auto buildPayload = [&](bool includeVolcThinking) -> char * {
        cJSON *req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "model", llmModel);
        if (settings_.llmStream) {
            cJSON_AddBoolToObject(req, "stream", true);
        }
        if (settings_.llmDisableThinking) {
            if (urlContains(llmUrl, "generativelanguage.googleapis.com")) {
                cJSON *extra = cJSON_AddObjectToObject(req, "extra_body");
                cJSON *google = cJSON_AddObjectToObject(extra, "google");
                cJSON *tcfg = cJSON_AddObjectToObject(google, "thinking_config");
                cJSON_AddNumberToObject(tcfg, "thinking_budget", 0);
            } else if (includeVolcThinking && urlContains(llmUrl, "volces.com")) {
                cJSON *thinking = cJSON_AddObjectToObject(req, "thinking");
                cJSON_AddStringToObject(thinking, "type", "disabled");
            }
        }

        cJSON *messages = cJSON_AddArrayToObject(req, "messages");
        std::string sysPrompt = settings_.systemPrompt;
        if (phone_ != nullptr && phone_->isEnabled()) {
            sysPrompt += phone_->buildPromptAppendix();
        }
        if (!sysPrompt.empty()) {
            cJSON *sysMsg = cJSON_CreateObject();
            cJSON_AddStringToObject(sysMsg, "role", "system");
            cJSON_AddStringToObject(sysMsg, "content", sysPrompt.c_str());
            cJSON_AddItemToArray(messages, sysMsg);
        }

        for (const auto &turn : history_) {
            cJSON *m = cJSON_CreateObject();
            cJSON_AddStringToObject(m, "role", turn.role.c_str());
            cJSON_AddStringToObject(m, "content", turn.content.c_str());
            cJSON_AddItemToArray(messages, m);
        }

        cJSON *usrMsg = cJSON_CreateObject();
        cJSON_AddStringToObject(usrMsg, "role", "user");
        cJSON_AddStringToObject(usrMsg, "content", userText.c_str());
        cJSON_AddItemToArray(messages, usrMsg);

        char *out = cJSON_PrintUnformatted(req);
        cJSON_Delete(req);
        return out;
    };

    const bool deferDisp =
        (tts_ != nullptr && tts_->isConfigured()) || (phone_ != nullptr && phone_->isEnabled());
    const bool tryVolcThinking = isVolc && settings_.llmDisableThinking && !volcThinkingUnsupported_;
    char *payload = buildPayload(tryVolcThinking);
    if (payload == nullptr) {
        outErr = "请求构造失败";
        return false;
    }

    StreamContext ctx;
    ctx.directAudio = false;
    ctx.deferDisplay = deferDisp;
    ctx.startMs = millis();
    int httpCode = 0;
    std::string errBody;
    bool ok = executeLlmPost(llmUrl, llmKey, payload, strlen(payload), ctx, outErr, &httpCode, &errBody);
    cJSON_free(payload);

    // Non-thinking Doubao models reject the "thinking" field with HTTP 400 -> cache and retry once cleanly
    if (!ok && tryVolcThinking && httpCode == 400 && errBody.find("thinking") != std::string::npos) {
        volcThinkingUnsupported_ = true;
        Serial.println("[LLM] Volcengine model does not use thinking param, retrying without it");
        payload = buildPayload(false);
        if (payload != nullptr) {
            ctx = StreamContext();
            ctx.directAudio = false;
            ctx.deferDisplay = deferDisp;
            ctx.startMs = millis();
            ok = executeLlmPost(llmUrl, llmKey, payload, strlen(payload), ctx, outErr);
            cJSON_free(payload);
        }
    }

    outReply = trimWhitespace(ctx.assistantReply);
    return ok;
}
