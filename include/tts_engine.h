#pragma once

#include "app_settings.h"
#include "audio_output.h"
#include <esp_partition.h>
#include <esp_tts.h>
#include <stdint.h>
#include <string>

class NetworkClient;

using TtsTextDeltaCallback = void (*)(const std::string &delta, void *ctx);

class TtsEngine {
  public:
    bool begin(AudioOutput &audioOut, const AppSettings &settings);
    void end();

    bool isConfigured() const;
    bool isLocalReady() const { return localTts_ != nullptr; }
    bool isVolcConfigured() const;
    bool isCloudConfigured() const;
    bool speak(const std::string &text, std::string &outErr,
               TtsTextDeltaCallback deltaCb = nullptr, void *deltaCtx = nullptr);
    bool speakLocalAlert(const std::string &text,
                         TtsTextDeltaCallback deltaCb = nullptr, void *deltaCtx = nullptr);

    void requestStop();
    void clearStop();
    bool isStopRequested() const { return stopRequested_; }

  private:
    bool initLocalTts();
    bool useGeminiProvider() const;
    bool speakLocal(const std::string &text, std::string &outErr,
                    TtsTextDeltaCallback deltaCb, void *deltaCtx);
    bool speakVolcengine(const std::string &text, std::string &outErr,
                         TtsTextDeltaCallback deltaCb, void *deltaCtx);
    bool speakGemini(const std::string &text, std::string &outErr,
                     TtsTextDeltaCallback deltaCb, void *deltaCtx);
    bool speakOpenAi(const std::string &text, std::string &outErr,
                     TtsTextDeltaCallback deltaCb, void *deltaCtx);
    static std::string prepareLocalChineseText(const std::string &in);

    AudioOutput *audioOut_ = nullptr;
    AppSettings settings_;
    volatile bool stopRequested_ = false;

    // Local offline ESP-TTS (Xiaole)
    esp_tts_voice_t *localVoice_ = nullptr;
    esp_tts_handle_t localTts_ = nullptr;
    esp_partition_mmap_handle_t mmapHandle_ = 0;
    const void *mappedVoiceData_ = nullptr;
    void *psramVoiceData_ = nullptr;
    uint32_t localSampleRate_ = 16000;
};
