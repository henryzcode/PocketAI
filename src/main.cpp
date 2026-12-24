#include "app_settings.h"
#include "audio_input.h"
#include "audio_output.h"
#include "companion_link.h"
#include "display_ui.h"
#include "runtime_secrets.h"
#include "tts_engine.h"
#include "voice_chat.h"
#include "wake_engine.h"
#include <Arduino.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

namespace {

enum class AppState : uint8_t {
    IDLE,
    DIMMING,
    SLEEPING,
    LISTENING,
    PROCESSING,
};

AppSettings settings;
DisplayUI ui;
AudioInput audioIn;
AudioOutput audioOut;
WakeEngine wakeEngine;
TtsEngine ttsEngine;
VoiceChat voiceChat;
CompanionLink companionLink;

AppState appState = AppState::IDLE;
bool workerDone = false;
bool companionTurnActive = false;
bool companionTtsEndSeen = false;
bool companionKeepTurnAfterTts = false;
FaceMode companionEndFace = FaceMode::HAPPY;
uint32_t companionLastEvtMs = 0;
uint32_t overlayClearAtMs = 0;
bool overlayIsArtwork = false;
std::string pendingScreenPin;
bool ttsSyncActive = false;
uint32_t ttsFirstDeltaMs = 0;
uint32_t idleClearSubtitleAtMs = 0;
uint32_t idleSinceMs = 0;
uint32_t dimStartMs = 0;

constexpr uint32_t SUBTITLE_IDLE_HOLD_MS = 3000;
constexpr uint32_t COMPANION_TURN_TIMEOUT_MS = 45000;

void onAfeAudioFrame(const int16_t *pcm, size_t samples, vad_state_t vad, void *ctx) {
    static_cast<VoiceChat *>(ctx)->onAudioFrame(pcm, samples, vad);
}

void onCompanionMicPcm(const int16_t *pcm, size_t samples, void *ctx) {
    static_cast<CompanionLink *>(ctx)->pushMicPcm(pcm, samples);
}

void haltWithError(const char *line1, const char *line2) {
    Serial.printf("[FATAL] %s | %s\n", line1, line2 ? line2 : "");
    ui.showError(line1, line2);
    if (ttsEngine.isLocalReady()) {
        std::string spoken = line1 ? line1 : "";
        if (line2 && line2[0] != '\0') {
            if (!spoken.empty()) spoken += "，";
            spoken += line2;
        }
        ttsEngine.speakLocalAlert(spoken);
    }
    while (true) {
        delay(1000);
    }
}

std::string idleHeaderStatus() {
    if (companionLink.isConnected()) return "手机已连";
    if (!voiceChat.hasApiConfig()) return "未配API";
    return voiceChat.isWiFiConnected() ? "在线" : "离线";
}

FaceMode idleFaceMode() {
    if (companionLink.isConnected()) return FaceMode::NEUTRAL;
    return voiceChat.isWiFiConnected() ? FaceMode::NEUTRAL : FaceMode::SLEEPY;
}

bool startsWith(const char *str, const char *prefix) {
    if (!str || !prefix) return false;
    return strncmp(str, prefix, strlen(prefix)) == 0;
}

void wakeFromSleepIfNeeded() {
    if (appState == AppState::SLEEPING) {
        ui.wakeScreen();
        if (WiFi.getMode() != WIFI_OFF) {
            WiFi.setSleep(false);
        }
        wakeEngine.setDetectCore(1);
        appState = AppState::IDLE;
    } else if (appState == AppState::DIMMING) {
        ui.wakeScreen();
        appState = AppState::IDLE;
    }
    idleSinceMs = millis();
}

void enterIdle(bool holdSubtitle = false) {
    appState = AppState::IDLE;
    companionTurnActive = false;
    companionTtsEndSeen = false;
    ttsSyncActive = false;
    ttsFirstDeltaMs = 0;
    voiceChat.setPlaybackActive(false);
    idleSinceMs = millis();
    ui.wakeScreen();
    ui.setStatus(idleHeaderStatus());
    if (holdSubtitle) {
        const FaceMode cur = ui.faceMode();
        if (cur != FaceMode::HAPPY && cur != FaceMode::SAD && cur != FaceMode::ANGRY) {
            ui.setFaceMode(idleFaceMode());
        }
        idleClearSubtitleAtMs = millis() + SUBTITLE_IDLE_HOLD_MS;
        ui.renderFrame();
    } else {
        ui.setFaceMode(idleFaceMode());
        idleClearSubtitleAtMs = 0;
        ui.clearSubtitle();
    }
    wakeEngine.setMultiNetPaused(false);
    wakeEngine.resetVad();
    wakeEngine.setWakeWordEnabled(true);

    if (!pendingScreenPin.empty()) {
        const std::string pin = pendingScreenPin;
        pendingScreenPin.clear();
        overlayIsArtwork = false;
        overlayClearAtMs = millis() + 25000U;
        idleSinceMs = millis();
        ui.showPairingPin(pin.c_str());
    }
}

void enterListening(const WakeEvent *wakeEvt = nullptr) {
    appState = AppState::LISTENING;
    companionTurnActive = false;
    companionTtsEndSeen = false;
    companionKeepTurnAfterTts = false;
    overlayClearAtMs = 0;
    overlayIsArtwork = false;
    ttsSyncActive = false;
    ttsFirstDeltaMs = 0;
    idleClearSubtitleAtMs = 0;
    wakeEngine.setWakeWordEnabled(false);
    ui.clearOverlay();
    ui.setFaceMode(FaceMode::LISTENING);
    ui.setStatus("请说话");
    ui.clearSubtitle();
    ui.wakeScreen();
    if (settings.ttsWakeChime && audioOut.isReady()) {
        voiceChat.setPlaybackActive(true);
        audioOut.clearStop();
        audioOut.playWakeChime();
        delay(80);
        voiceChat.setPlaybackActive(false);
    }
    const bool companionMode = companionLink.isConnected();
    voiceChat.setSuppressLiveStt(companionMode);
    if (companionMode) {
        if (wakeEvt != nullptr) {
            companionLink.notifyWake(wakeEvt->word, wakeEvt->source, wakeEvt->confidence);
        }
        companionLink.startAudioStream(settings.sampleRate);
    }
    wakeEngine.resetVad();
    voiceChat.startRecording();
}

void enterSleep() {
    ui.sleepScreen();
    // Move sr_detect to Core 0 so Core 0 runs the entire wake pipeline while Core 1 halts in WAITI sleep
    wakeEngine.setDetectCore(0);
    if (WiFi.getMode() != WIFI_OFF && !companionLink.isConnected()) {
        WiFi.setSleep(true);
    }
    appState = AppState::SLEEPING;
    Serial.println("[POWER] Screen OFF | Core 1 entering sleep (Core 0 listening)");
}

void exitSleepAndListen(const WakeEvent *wakeEvt = nullptr) {
    const uint32_t t0 = millis();
    // Light up the screen immediately on wake before migrating detection back to Core 1
    ui.setFaceMode(FaceMode::LISTENING);
    ui.setStatus("请说话");
    ui.clearSubtitle();
    ui.wakeScreen();
    if (WiFi.getMode() != WIFI_OFF) {
        WiFi.setSleep(false);
    }
    wakeEngine.setDetectCore(1);
    Serial.printf("[POWER] Screen ON | Core 1 resumed (%lu ms)\n",
                  static_cast<unsigned long>(millis() - t0));
    enterListening(wakeEvt);
}

void handleCompanionEvents(uint32_t now) {
    CompanionEvent cevt;
    while (companionLink.pollEvent(cevt)) {
        companionLastEvtMs = now;
        switch (cevt.type) {
            case CompanionEventType::CONNECTED:
                Serial.printf("[PocketLink] Seamless handover -> Phone Companion (%s)\n", cevt.text);
                if (WiFi.getMode() != WIFI_OFF) {
                    WiFi.setSleep(false);
                }
                wakeFromSleepIfNeeded();
                if (appState == AppState::IDLE) {
                    ui.setStatus("手机已连");
                    ui.setFaceMode(FaceMode::HAPPY);
                    ui.setSubtitle(std::string("已连接手机：") + (cevt.text[0] ? cevt.text : "PocketApp"));
                    idleClearSubtitleAtMs = now + SUBTITLE_IDLE_HOLD_MS;
                    ui.renderFrame();
                }
                break;

            case CompanionEventType::DISCONNECTED:
                Serial.println("[PocketLink] Phone disconnected -> Standalone Cloud Fallback");
                companionLink.stopPlayback();
                voiceChat.setSuppressLiveStt(false);
                if (companionTurnActive) {
                    ui.finishAssistantStream();
                    enterIdle(false);
                } else if (appState == AppState::IDLE) {
                    ui.setStatus(idleHeaderStatus());
                    ui.setFaceMode(idleFaceMode());
                }
                break;

            case CompanionEventType::SHOW_PIN:
                wakeFromSleepIfNeeded();
                if (appState == AppState::IDLE) {
                    pendingScreenPin.clear();
                    overlayIsArtwork = false;
                    overlayClearAtMs = now + 25000U;
                    idleSinceMs = now;
                    ui.showPairingPin(cevt.text);
                } else {
                    // Phone connected while boot greeting/processing was active: display giant PIN as soon as IDLE
                    pendingScreenPin = cevt.text;
                }
                break;

            case CompanionEventType::ARTWORK_READY: {
                wakeFromSleepIfNeeded();
                int imgW = 0, imgH = 0;
                const uint16_t *pixels = companionLink.artworkRgb565(imgW, imgH);
                if (pixels && imgW > 0 && imgH > 0) {
                    overlayIsArtwork = true;
                    overlayClearAtMs = now + 20000U;
                    idleSinceMs = now;
                    ui.showArtwork(pixels, imgW, imgH, cevt.text);
                    Serial.printf("[UI] Displayed artwork %dx%d (%s)\n", imgW, imgH, cevt.text);
                }
                break;
            }

            case CompanionEventType::WIFI_RECONNECT: {
                wakeFromSleepIfNeeded();
                companionLink.stopPlayback();
                overlayClearAtMs = 0;
                overlayIsArtwork = false;
                ui.clearOverlay();
                ui.setFaceMode(FaceMode::THINKING);
                ui.setStatus("切换Wi-Fi...");
                ui.setSubtitle(std::string("正在连接：") + cevt.text);
                ui.renderFrame();
                // Allow the WebSocket wifi_set_ack frame to flush to the phone before disconnecting
                delay(1000);
                WiFi.disconnect(false, false);
                delay(200);
                voiceChat.connectWiFi();
                if (voiceChat.isWiFiConnected()) {
                    ui.setFaceMode(FaceMode::HAPPY);
                    ui.setStatus("在线");
                    ui.setSubtitle(std::string("Wi-Fi已连：") + WiFi.localIP().toString().c_str());
                } else {
                    ui.setFaceMode(FaceMode::SAD);
                    ui.setStatus("离线");
                    ui.setSubtitle("新 Wi-Fi 连接失败，请检查密码");
                }
                idleClearSubtitleAtMs = millis() + 6000U;
                idleSinceMs = millis();
                ui.renderFrame();
                break;
            }

            case CompanionEventType::STATE:
                wakeFromSleepIfNeeded();
                if (!overlayIsArtwork && ui.isOverlayActive()) {
                    overlayClearAtMs = 0;
                    ui.clearOverlay();
                }
                ui.setFaceMode(cevt.face);
                if (cevt.text[0] != '\0') {
                    ui.setStatus(cevt.text);
                }
                ui.renderFrame();
                break;

            case CompanionEventType::SUBTITLE:
                wakeFromSleepIfNeeded();
                if (!overlayIsArtwork && ui.isOverlayActive()) {
                    overlayClearAtMs = 0;
                    ui.clearOverlay();
                }
                if (cevt.flag) {
                    ui.clearSubtitle();
                } else {
                    ui.setSubtitle(cevt.text);
                }
                ui.renderFrame();
                break;

            case CompanionEventType::TOOL_STATUS:
                wakeFromSleepIfNeeded();
                if (!overlayIsArtwork && ui.isOverlayActive()) {
                    overlayClearAtMs = 0;
                    ui.clearOverlay();
                }
                ui.setFaceMode(FaceMode::THINKING);
                ui.setStatus(cevt.text[0] ? cevt.text : "执行工具...");
                ui.renderFrame();
                break;

            case CompanionEventType::TTS_START:
                wakeFromSleepIfNeeded();
                if (!overlayIsArtwork && ui.isOverlayActive()) {
                    overlayClearAtMs = 0;
                    ui.clearOverlay();
                }
                appState = AppState::PROCESSING;
                companionTurnActive = true;
                companionTtsEndSeen = false;
                companionKeepTurnAfterTts = false;
                companionEndFace = FaceMode::HAPPY;
                ttsSyncActive = true;
                ttsFirstDeltaMs = 0;
                ui.setFaceMode(FaceMode::SPEAKING);
                ui.setStatus("播报中...");
                ui.startAssistantStream();
                if (cevt.text[0] != '\0') {
                    ui.appendAssistantStream(cevt.text);
                }
                ui.renderFrame();
                wakeEngine.setWakeWordEnabled(true);
                break;

            case CompanionEventType::TEXT_DELTA:
                if (ttsSyncActive && ttsFirstDeltaMs == 0) {
                    ttsFirstDeltaMs = now;
                }
                if (ui.faceMode() != FaceMode::SAD) {
                    ui.setFaceMode(FaceMode::SPEAKING);
                }
                ui.appendAssistantStream(cevt.text);
                break;

            case CompanionEventType::TTS_END:
                companionTtsEndSeen = true;
                companionKeepTurnAfterTts = cevt.flag;
                companionEndFace = cevt.face;
                break;

            case CompanionEventType::TTS_CANCEL:
                companionLink.stopPlayback();
                if (companionTurnActive) {
                    ui.finishAssistantStream();
                    enterIdle(false);
                }
                break;

            case CompanionEventType::ERROR_MSG:
                wakeFromSleepIfNeeded();
                companionLink.stopPlayback();
                ui.setFaceMode(FaceMode::SAD);
                ui.setStatus("手机端错误");
                ui.setSubtitle(cevt.text);
                ui.renderFrame();
                if (cevt.flag && ttsEngine.isLocalReady() && cevt.text[0] != '\0') {
                    voiceChat.setPlaybackActive(true);
                    ttsEngine.speakLocalAlert(cevt.text);
                    voiceChat.setPlaybackActive(false);
                }
                enterIdle(true);
                break;
        }
    }
}

}  // namespace

void setup() {
    // Keep Core 1 UI loop() above sr_detect (prio 1) so subtitles & eyes stay strictly in sync with TTS
    vTaskPrioritySet(nullptr, 2);

    Serial.begin(115200);
    delay(400);

    Serial.println("\n=== PocketAI ESP32-S3 Boot ===");
    settings.load();
    RuntimeSecrets::instance().begin(settings.companionPairPin);

    ui.begin(settings.lcdBrightness, settings.lcdRotation);
    ui.showBoot(settings.bootText.c_str());

    Serial.printf("PSRAM: %lu / %lu bytes free | Heap: %lu bytes free\n",
                  static_cast<unsigned long>(ESP.getFreePsram()),
                  static_cast<unsigned long>(ESP.getPsramSize()),
                  static_cast<unsigned long>(ESP.getFreeHeap()));

    if (!psramFound()) {
        haltWithError("PSRAM 未就绪", "检查 OPI PSRAM 配置");
    }

    // Initialize speaker & offline ESP-TTS BEFORE lowering extmem threshold so ESP-TTS's hot AMR-WB
    // decoder workspace stays in fast 0-wait-state internal SRAM (prevents I2S underrun/crackling)
    if (settings.ttsEnabled) {
        if (!audioOut.begin(settings.ttsSampleRate, settings.ttsVolume)) {
            Serial.println("[WARN] MAX98357A init failed, continuing without TTS");
        }
    }
    ttsEngine.begin(audioOut, settings);

    // Route general malloc >= 256 B into 8 MB OPI PSRAM so internal DRAM stays abundant for Wi-Fi + TLS
    heap_caps_malloc_extmem_enable(256);

    if (!audioIn.begin(settings.sampleRate, settings.micGainShift, settings.hpfEnabled)) {
        haltWithError("麦克风初始化失败", "检查 INMP441 接线");
    }

    if (!wakeEngine.begin(audioIn, settings)) {
        haltWithError("语音模型加载失败", "请重新烧录模型分区");
    }

    if (!voiceChat.begin(settings)) {
        haltWithError("语音缓存分配失败", "检查 PSRAM 状态");
    }

    voiceChat.setTtsEngine(&ttsEngine);

    wakeEngine.setAudioFrameCallback(onAfeAudioFrame, &voiceChat);
    voiceChat.connectWiFi();

    if (settings.companionEnabled) {
        if (companionLink.begin(settings, audioOut)) {
            voiceChat.setCompanionStreamSink(onCompanionMicPcm, &companionLink);
        }
    }

    bool bootAlert = false;
    std::string bootSpoken = settings.greeting;
    if (!voiceChat.isWiFiConnected()) {
        bootAlert = true;
        bootSpoken = "你好，我是小智，当前网络未连接，请检查无线网络";
    } else if (!voiceChat.hasApiConfig() && !settings.companionEnabled) {
        bootAlert = true;
        bootSpoken = "你好，我是小智，请先在配置文件中填写无线网和接口密钥";
    }

    const bool canSpeakBoot =
        (bootAlert || settings.ttsSpeakGreeting) &&
        (ttsEngine.isLocalReady() || (ttsEngine.isConfigured() && voiceChat.isWiFiConnected()));
    if (canSpeakBoot) {
        // Keep wake-word off during boot greeting/alert ("你好！我是小智") to avoid self-triggering
        wakeEngine.setWakeWordEnabled(false);
        appState = AppState::PROCESSING;
        workerDone = false;
        ttsSyncActive = true;
        ttsFirstDeltaMs = 0;
        ui.setFaceMode(bootAlert ? FaceMode::SAD : FaceMode::SPEAKING);
        ui.setStatus(bootAlert ? "报错中..." : "播报中...");
        ui.startAssistantStream();
        ui.renderFrame();
        if (!voiceChat.startSpeakText(bootSpoken, bootAlert)) {
            ui.setFaceMode(bootAlert ? FaceMode::SAD : FaceMode::HAPPY);
            ui.setSubtitle(bootSpoken);
            enterIdle(true);
        }
    } else {
        ui.setFaceMode(bootAlert ? FaceMode::SAD : FaceMode::HAPPY);
        ui.setStatus(idleHeaderStatus());
        ui.setSubtitle(bootSpoken);
        appState = AppState::IDLE;
        idleSinceMs = millis();
        idleClearSubtitleAtMs = idleSinceMs + SUBTITLE_IDLE_HOLD_MS;
    }

    Serial.printf("[READY] PocketAI RoboEyes UI ready | auto-sleep=%lu ms (fade=%lu ms) | IntHeap=%lu B (maxBlk=%lu B)\n",
                  static_cast<unsigned long>(settings.lcdSleepTimeoutMs),
                  static_cast<unsigned long>(settings.lcdFadeOutMs),
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

void loop() {
    const uint32_t now = millis();

    handleCompanionEvents(now);

    if (appState == AppState::SLEEPING) {
        // Core 1 halts in WAITI sleep while Core 0 keeps running I2S + ESP-SR WakeNet9/MultiNet7
        // When a phone companion is connected, poll every 200 ms so phone-initiated TTS wakes screen
        const uint32_t waitMs = companionLink.isConnected() ? 200U : UINT32_MAX;
        WakeEvent evt;
        if (wakeEngine.waitWakeEvent(evt, waitMs)) {
            Serial.printf("[WAKE-FROM-SLEEP] word=\"%s\" src=%s conf=%.2f vol=%.1f dBFS\n",
                          evt.word, evt.source, evt.confidence, evt.dataVolumeDb);
            exitSleepAndListen(&evt);
        }
        return;
    }

    if (appState == AppState::IDLE) {
        if (overlayClearAtMs != 0 && static_cast<int32_t>(now - overlayClearAtMs) >= 0) {
            overlayClearAtMs = 0;
            overlayIsArtwork = false;
            ui.setFaceMode(idleFaceMode());
            ui.setStatus(idleHeaderStatus());
            ui.clearSubtitle();
            ui.clearOverlay();
            idleSinceMs = now;
        }
        if (idleClearSubtitleAtMs != 0 && static_cast<int32_t>(now - idleClearSubtitleAtMs) >= 0) {
            idleClearSubtitleAtMs = 0;
            ui.setFaceMode(idleFaceMode());
            ui.setStatus(idleHeaderStatus());
            ui.clearSubtitle();
        }

        WakeEvent evt;
        if (wakeEngine.pollWakeEvent(evt)) {
            Serial.printf("[WAKE] word=\"%s\" src=%s conf=%.2f vol=%.1f dBFS\n",
                          evt.word, evt.source, evt.confidence, evt.dataVolumeDb);
            enterListening(&evt);
            return;
        }

        if (!ui.isOverlayActive() && settings.lcdSleepTimeoutMs > 0 &&
            (now - idleSinceMs) >= settings.lcdSleepTimeoutMs) {
            idleClearSubtitleAtMs = 0;
            ui.setFaceMode(FaceMode::SLEEPY);
            ui.clearSubtitle();
            ui.renderFrame();
            if (settings.lcdFadeOutMs == 0) {
                enterSleep();
            } else {
                dimStartMs = now;
                appState = AppState::DIMMING;
                Serial.println("[POWER] Dimming screen before sleep...");
            }
            return;
        }
    } else if (appState == AppState::DIMMING) {
        WakeEvent evt;
        if (wakeEngine.pollWakeEvent(evt)) {
            Serial.printf("[WAKE-MID-DIM] word=\"%s\" src=%s conf=%.2f vol=%.1f dBFS\n",
                          evt.word, evt.source, evt.confidence, evt.dataVolumeDb);
            enterListening(&evt);
            return;
        }

        const uint32_t elapsed = now - dimStartMs;
        if (elapsed >= settings.lcdFadeOutMs) {
            enterSleep();
            return;
        }
        const float remain =
            1.0f - static_cast<float>(elapsed) / static_cast<float>(settings.lcdFadeOutMs);
        // Quadratic perceptual fade produces smooth LED dimming to the human eye
        const uint8_t level =
            static_cast<uint8_t>(settings.lcdBrightness * remain * remain + 0.5f);
        ui.setBacklight(level);
    } else if (appState == AppState::LISTENING) {
        voiceChat.tickListening(now);

        ChatEvent evt;
        while (voiceChat.pollEvent(evt)) {
            if (evt.type == ChatEventType::USER_DRAFT) {
                ui.setSubtitle(evt.text);
            }
        }

        if (voiceChat.hasDetectedSpeech()) {
            ui.setStatus("聆听中");
        }

        if (voiceChat.isRecordingFinished()) {
            if (!voiceChat.hasValidSpeech()) {
                Serial.println("[LISTENING] No speech detected, back to IDLE");
                if (companionLink.isConnected()) {
                    companionLink.cancelAudioStream("no_speech");
                }
                enterIdle(false);
            } else if (companionLink.isConnected()) {
                appState = AppState::PROCESSING;
                companionTurnActive = true;
                companionTtsEndSeen = false;
                companionEndFace = FaceMode::HAPPY;
                companionLastEvtMs = now;
                ui.setFaceMode(FaceMode::THINKING);
                ui.setStatus("手机处理中...");
                ui.renderFrame();
                companionLink.endAudioStream(voiceChat.recordedDurationMs(), "vad_silence");
                wakeEngine.setWakeWordEnabled(true);
            } else {
                // Seamless fallback: if phone is absent or disconnected mid-speech,
                // process the already-captured PSRAM audio buffer locally on ESP32
                appState = AppState::PROCESSING;
                companionTurnActive = false;
                workerDone = false;
                ui.setFaceMode(FaceMode::THINKING);
                ui.setStatus("识别中...");
                ui.renderFrame();
                if (!voiceChat.startProcessing()) {
                    enterIdle(false);
                } else {
                    wakeEngine.setWakeWordEnabled(true);
                }
            }
        }
    } else if (appState == AppState::PROCESSING) {
        const bool activePlayback =
            companionTurnActive ? companionLink.isPlaybackActive() : voiceChat.isPlaybackActive();
        if (companionTurnActive) {
            voiceChat.setPlaybackActive(activePlayback);
        }
        // Pause MultiNet7 while audio is actively playing so Core 1 does not saturate the shared
        // OPI PSRAM / Flash MSPI bus (WakeNet9 "你好小智" still remains active for instant barge-in)
        wakeEngine.setMultiNetPaused(activePlayback);

        // Check barge-in wake word first: instantly interrupt LLM / TTS playback
        WakeEvent wakeEvt;
        if (wakeEngine.pollWakeEvent(wakeEvt)) {
            Serial.printf("[BARGE-IN] word=\"%s\" src=%s conf=%.2f\n",
                          wakeEvt.word, wakeEvt.source, wakeEvt.confidence);
            if (companionTurnActive) {
                companionLink.notifyBargeIn(wakeEvt.word);
                companionTurnActive = false;
                voiceChat.setPlaybackActive(false);
            } else {
                voiceChat.abortProcessing();
            }
            ui.finishAssistantStream();
            enterListening(&wakeEvt);
            delay(10);
            return;
        }

        if (companionTurnActive) {
            uint32_t charDelay = 0;
            if (!ttsSyncActive && !activePlayback) {
                const float syncScale =
                    (settings.ttsTextSyncSpeed > 0.1f) ? settings.ttsTextSyncSpeed : 1.0f;
                charDelay = static_cast<uint32_t>(settings.streamCharDelayMs / syncScale + 0.5f);
            }
            ui.tickStream(now, charDelay);

            if (companionTtsEndSeen && !companionLink.isTtsBusy() && !ui.hasPendingStream()) {
                ui.finishAssistantStream();
                if (companionKeepTurnAfterTts) {
                    companionTtsEndSeen = false;
                    companionKeepTurnAfterTts = false;
                    ttsSyncActive = false;
                    companionLastEvtMs = now;
                    ui.setFaceMode(FaceMode::THINKING);
                    ui.setStatus("执行中...");
                    ui.renderFrame();
                } else {
                    ui.setFaceMode(companionEndFace);
                    enterIdle(true);
                }
            } else if (!companionLink.isTtsBusy() &&
                       (now - companionLastEvtMs) > COMPANION_TURN_TIMEOUT_MS) {
                Serial.println("[PocketLink] Companion turn timed out, returning to IDLE");
                ui.finishAssistantStream();
                enterIdle(false);
            }
        } else {
            ChatEvent evt;
            while (voiceChat.pollEvent(evt)) {
                switch (evt.type) {
                    case ChatEventType::STATUS:
                        ui.setStatus(evt.text);
                        if (startsWith(evt.text, "播报")) {
                            ttsSyncActive = true;
                            ttsFirstDeltaMs = 0;
                            ui.setFaceMode(FaceMode::SPEAKING);
                            ui.startAssistantStream();
                        } else if (startsWith(evt.text, "报错")) {
                            ttsSyncActive = true;
                            ttsFirstDeltaMs = 0;
                            ui.setFaceMode(FaceMode::SAD);
                            ui.startAssistantStream();
                        } else if (startsWith(evt.text, "思考") || startsWith(evt.text, "识别") ||
                                   startsWith(evt.text, "执行")) {
                            ui.setFaceMode(FaceMode::THINKING);
                        }
                        break;
                    case ChatEventType::USER_DRAFT:
                    case ChatEventType::USER_MESSAGE:
                        ui.setSubtitle(evt.text);
                        break;
                    case ChatEventType::ASSISTANT_DELTA:
                        if (ttsSyncActive && ttsFirstDeltaMs == 0) {
                            ttsFirstDeltaMs = now;
                            Serial.printf("[UI-SYNC] First delta at %lu ms\n",
                                          static_cast<unsigned long>(now));
                        }
                        if (ui.faceMode() != FaceMode::SAD) {
                            ui.setFaceMode(FaceMode::SPEAKING);
                        }
                        ui.appendAssistantStream(evt.text);
                        break;
                    case ChatEventType::ASSISTANT_MESSAGE:
                        if (strstr(evt.text, "失败") || strstr(evt.text, "错误") ||
                            strstr(evt.text, "超时") || strstr(evt.text, "未连接")) {
                            ui.setFaceMode(FaceMode::SAD);
                        } else {
                            ui.setFaceMode(FaceMode::HAPPY);
                        }
                        ui.setSubtitle(evt.text);
                        break;
                    case ChatEventType::DONE:
                        workerDone = true;
                        break;
                }
            }

            uint32_t charDelay = 0;
            if (!ttsSyncActive && !voiceChat.isPlaybackActive()) {
                const float syncScale =
                    (settings.ttsTextSyncSpeed > 0.1f) ? settings.ttsTextSyncSpeed : 1.0f;
                charDelay = static_cast<uint32_t>(settings.streamCharDelayMs / syncScale + 0.5f);
            }
            ui.tickStream(now, charDelay);
            if (workerDone && !ui.hasPendingStream()) {
                if (ttsSyncActive && ttsFirstDeltaMs != 0) {
                    Serial.printf("[UI-SYNC] Stream finished span=%lu ms\n",
                                  static_cast<unsigned long>(now - ttsFirstDeltaMs));
                }
                ui.finishAssistantStream();
                enterIdle(true);
            }
        }
    }

    ui.tickAnimation(now);
    delay(5);
}
