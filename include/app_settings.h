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

    // Audio
    uint32_t sampleRate = 16000;
    uint32_t uploadSampleRate = 8000;
    uint8_t micGainShift = 14;

    // WakeNet & MultiNet
    std::string modelPartition = "model";
    float wakenetThreshold = 0.0f;
    float customWakeThreshold = 0.25f;
    int customWakeDurationMs = 3000;
    std::vector<WakePhraseConfig> wakePhrases;

    // VAD recording
    int vadMode = 3;
    int vadMinNoiseMs = 600;
    float vadEnergyThresholdDb = -42.0f;
    uint32_t wakeGuardMs = 450;
    uint32_t preRollMs = 280;
    uint32_t minSpeechMs = 280;
    uint32_t silenceTimeoutMs = 1500;
    uint32_t noSpeechTimeoutMs = 6000;
    uint32_t minRecordMs = 400;
    uint32_t maxRecordMs = 12000;

    // Chat
    std::string assistantName = "小智";
    std::string greeting = "你好！我是小智，你的AI助手";
    std::string wakeHint = "喊「小智小智」或「你好小智」";
    std::string systemPrompt = "你是小智，用户的随身AI助手。请用简洁自然的中文回答，每次回复控制在60字以内，不使用Markdown格式。";
    int maxHistoryTurns = 6;
    int maxUiMessages = 12;
    std::string sttLanguage = "zh";
    bool liveSttEnabled = true;
    uint32_t liveSttIntervalMs = 1200;
    bool directAudio = false;
    bool llmStream = true;
    bool llmDisableThinking = true;

    // UI
    std::string bootText = "加载中……";
    uint32_t meterIntervalMs = 66;
    uint32_t streamCharDelayMs = 35;

    // Network
    uint32_t wifiTimeoutMs = 8000;
    uint32_t httpTimeoutMs = 20000;

    bool load();
};
