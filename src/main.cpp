#include "app_settings.h"
#include "audio_input.h"
#include "display_ui.h"
#include "voice_chat.h"
#include "wake_engine.h"
#include <Arduino.h>

namespace {

enum class AppState : uint8_t {
    IDLE,
    LISTENING,
    PROCESSING,
};

AppSettings settings;
DisplayUI ui;
AudioInput audioIn;
WakeEngine wakeEngine;
VoiceChat voiceChat;

AppState appState = AppState::IDLE;
uint32_t lastMeterMs = 0;
bool workerDone = false;

void onAfeAudioFrame(const int16_t *pcm, size_t samples, vad_state_t vad, void *ctx) {
    static_cast<VoiceChat *>(ctx)->onAudioFrame(pcm, samples, vad);
}

void haltWithError(const char *line1, const char *line2) {
    Serial.printf("[FATAL] %s | %s\n", line1, line2 ? line2 : "");
    ui.showError(line1, line2);
    while (true) {
        delay(1000);
    }
}

std::string idleHeaderStatus() {
    if (!voiceChat.hasApiConfig()) return "未配API";
    return voiceChat.isWiFiConnected() ? "在线" : "离线";
}

void enterIdle() {
    appState = AppState::IDLE;
    ui.setStatus(idleHeaderStatus(), settings.wakeHint);
    wakeEngine.setWakeWordEnabled(true);
}

}  // namespace

void setup() {
    Serial.begin(115200);
    delay(400);

    Serial.println("\n=== PocketAI ESP32-S3 Boot ===");
    settings.load();

    ui.begin(settings.lcdBrightness, settings.lcdRotation);
    ui.setAssistantName(settings.assistantName);
    ui.setMaxMessages(settings.maxUiMessages);
    ui.showBoot(settings.bootText.c_str());

    Serial.printf("PSRAM: %lu / %lu bytes free | Heap: %lu bytes free\n",
                  static_cast<unsigned long>(ESP.getFreePsram()),
                  static_cast<unsigned long>(ESP.getPsramSize()),
                  static_cast<unsigned long>(ESP.getFreeHeap()));

    if (!psramFound()) {
        haltWithError("PSRAM 未就绪", "检查 OPI PSRAM 配置");
    }

    if (!audioIn.begin(settings.sampleRate, settings.micGainShift)) {
        haltWithError("麦克风初始化失败", "检查 INMP441 接线");
    }

    if (!wakeEngine.begin(audioIn, settings)) {
        haltWithError("语音模型加载失败", "请重新烧录模型分区");
    }

    if (!voiceChat.begin(settings)) {
        haltWithError("语音缓存分配失败", "检查 PSRAM 状态");
    }

    wakeEngine.setAudioFrameCallback(onAfeAudioFrame, &voiceChat);
    voiceChat.connectWiFi();

    ui.setStatus(idleHeaderStatus(), settings.wakeHint);
    ui.addMessage(ChatRole::ASSISTANT, settings.greeting);
    appState = AppState::IDLE;

    Serial.println("[READY] PocketAI chat ready");
}

void loop() {
    const uint32_t now = millis();

    if (appState == AppState::IDLE) {
        WakeEvent evt;
        if (wakeEngine.pollWakeEvent(evt)) {
            Serial.printf("[WAKE] word=\"%s\" src=%s conf=%.2f vol=%.1f dBFS\n",
                          evt.word, evt.source, evt.confidence, evt.dataVolumeDb);
            appState = AppState::LISTENING;
            ui.setStatus("请说话", "我在听，请说话...");
            voiceChat.startRecording();
        } else if (now - lastMeterMs >= settings.meterIntervalMs) {
            lastMeterMs = now;
            ui.setAudioLevel(wakeEngine.lastVolumeDb(), wakeEngine.isSpeechActive());
        }
    } else if (appState == AppState::LISTENING) {
        voiceChat.tickListening(now);

        // Drain live STT draft bubbles while the user is still speaking
        ChatEvent evt;
        while (voiceChat.pollEvent(evt)) {
            if (evt.type == ChatEventType::USER_DRAFT) {
                ui.setLiveUserMessage(evt.text);
            }
        }

        if (voiceChat.hasDetectedSpeech()) {
            ui.setStatus("聆听中", "正在听，说完停顿即可...");
        }

        if (now - lastMeterMs >= settings.meterIntervalMs) {
            lastMeterMs = now;
            ui.setAudioLevel(wakeEngine.lastVolumeDb(), wakeEngine.isSpeechActive());
        }

        if (voiceChat.isRecordingFinished()) {
            if (!voiceChat.hasValidSpeech()) {
                Serial.println("[LISTENING] No speech detected, back to IDLE");
                ui.clearLiveUserMessage();
                enterIdle();
            } else {
                appState = AppState::PROCESSING;
                workerDone = false;
                ui.setStatus("处理中", "整理语音...");
                if (!voiceChat.startProcessing()) {
                    enterIdle();
                }
            }
        }
    } else if (appState == AppState::PROCESSING) {
        ChatEvent evt;
        while (voiceChat.pollEvent(evt)) {
            switch (evt.type) {
                case ChatEventType::STATUS:
                    ui.setStatus("处理中", evt.text);
                    break;
                case ChatEventType::USER_DRAFT:
                    ui.setLiveUserMessage(evt.text);
                    break;
                case ChatEventType::USER_MESSAGE:
                    ui.addMessage(ChatRole::USER, evt.text);
                    break;
                case ChatEventType::ASSISTANT_DELTA:
                    ui.appendAssistantStream(evt.text);
                    break;
                case ChatEventType::ASSISTANT_MESSAGE:
                    ui.addMessage(ChatRole::ASSISTANT, evt.text);
                    break;
                case ChatEventType::DONE:
                    workerDone = true;
                    break;
            }
        }

        ui.tickStream(now, settings.streamCharDelayMs);
        if (workerDone && !ui.hasPendingStream()) {
            ui.finishAssistantStream();
            enterIdle();
        }
    }

    delay(10);
}
