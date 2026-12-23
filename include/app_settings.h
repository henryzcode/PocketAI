#pragma once

#include <stdint.h>
#include <string>
#include <vector>

struct WakePhraseConfig {
    int id;
    std::string pinyin;
    std::string display;
};

struct AppSettings {
    // LCD
    uint8_t lcdBrightness = 200;
    uint8_t lcdRotation = 0;
    uint32_t lcdSleepTimeoutMs = 30000;
    uint32_t lcdFadeOutMs = 800;

    // Audio
    uint32_t sampleRate = 16000;
    uint32_t uploadSampleRate = 16000;
    uint8_t micGainShift = 14;
    bool hpfEnabled = true;
    bool nsEnabled = true;
    int nsMode = 2;

    // WakeNet & MultiNet
    std::string modelPartition = "model";
    int wakenetMode = 95;
    float wakenetThreshold = 0.0f;
    float customWakeThreshold = 0.2f;
    int customWakeDurationMs = 3000;
    std::vector<WakePhraseConfig> wakePhrases;

    // VAD recording
    int vadMode = 4;
    int vadMinNoiseMs = 180;
    float vadNetThreshold = 0.72f;
    float vadEnergyThresholdDb = -42.0f;
    float snrMarginDb = 7.0f;
    float speechDropDb = 14.0f;
    uint32_t wakeGuardMs = 180;
    uint32_t preRollMs = 350;
    uint32_t minSpeechMs = 160;
    uint32_t minContinueSpeechMs = 96;
    uint32_t silenceTimeoutMs = 800;
    uint32_t noSpeechTimeoutMs = 4500;
    uint32_t minRecordMs = 320;
    uint32_t maxRecordMs = 12000;

    // TTS & speaker output
    bool ttsEnabled = true;
    std::string ttsProvider = "local";
    std::string ttsLocalPartition = "spiffs";
    int ttsLocalSpeed = 3;
    float ttsSpeechSpeed = 1.0f;
    float ttsTextSyncSpeed = 1.0f;
    int ttsVolume = 70;
    uint32_t ttsSampleRate = 24000;
    std::string ttsModel = "gemini-2.5-flash-preview-tts";
    std::string ttsVoice = "Kore";
    std::string ttsStylePrompt = "用自然友好、语速适中的语调朗读：";
    bool ttsWakeChime = true;
    bool ttsSpeakGreeting = true;

    // Chat
    std::string llmProvider = "auto";
    std::string sttProvider = "auto";
    std::string assistantName = "小智";
    std::string greeting = "你好！我是小智，你的AI助手";
    std::string systemPrompt = "你是小智，用户的随身AI助手。请用简洁自然的中文回答，每次回复控制在60字以内，不使用Markdown格式。";
    int maxHistoryTurns = 6;
    int maxUiMessages = 12;
    std::string sttLanguage = "zh";
    bool stt429Fallback = true;
    uint32_t sttFallbackCooldownMs = 600000;
    bool liveSttEnabled = true;
    uint32_t liveSttIntervalMs = 900;
    bool directAudio = false;
    bool llmStream = true;
    bool llmDisableThinking = true;

    // UI
    std::string bootText = "加载中……";
    uint32_t streamCharDelayMs = 20;

    // Network
    uint32_t wifiTimeoutMs = 8000;
    uint32_t httpTimeoutMs = 20000;

    // Phone control (iPhone BLE HID + Android Wireless ADB)
    bool phoneEnabled = true;
    std::string phoneDefaultTarget = "auto";
    bool phoneBleEnabled = true;
    std::string phoneBleName = "PocketAI";
    bool phoneAdbEnabled = true;
    uint16_t phoneAdbPort = 5555;
    uint32_t phoneAdbTimeoutMs = 4000;

    bool load();
};
