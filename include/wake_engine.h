#pragma once

#include "app_settings.h"
#include "audio_input.h"
#include <esp_afe_sr_iface.h>
#include <esp_mn_iface.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <model_path.h>
#include <stdint.h>
#include <vector>

struct WakeEvent {
    char word[32];
    const char *source;
    float confidence;
    float dataVolumeDb;
};

using AudioFrameCallback = void (*)(const int16_t *pcm, size_t samples, vad_state_t vad, void *ctx);

class WakeEngine {
  public:
    bool begin(AudioInput &audio, const AppSettings &settings);
    void end();

    bool pollWakeEvent(WakeEvent &out);
    bool waitWakeEvent(WakeEvent &out, uint32_t timeoutMs = UINT32_MAX);
    bool setDetectCore(BaseType_t targetCore);
    BaseType_t detectCore() const { return detectCore_; }
    void setWakeWordEnabled(bool enabled);
    void setMultiNetPaused(bool paused) { mnPaused_ = paused; }
    void resetVad();
    void setAudioFrameCallback(AudioFrameCallback cb, void *ctx = nullptr);

  private:
    bool initChineseMultiNet(const AppSettings &settings);
    const char *lookupPhraseDisplay(int cmdId) const;
    static void feedTaskEntry(void *arg);
    static void detectTaskEntry(void *arg);
    void runFeedLoop();
    void runDetectLoop();
    void emitWake(const char *word, const char *source, float confidence, float dbFs);

    AudioInput *audio_ = nullptr;
    srmodel_list_t *models_ = nullptr;
    const esp_afe_sr_iface_t *afeHandle_ = nullptr;
    esp_afe_sr_data_t *afeData_ = nullptr;

    const esp_mn_iface_t *multinet_ = nullptr;
    model_iface_data_t *mnData_ = nullptr;
    std::vector<WakePhraseConfig> phrases_;

    TaskHandle_t feedTask_ = nullptr;
    TaskHandle_t detectTask_ = nullptr;
    QueueHandle_t wakeQueue_ = nullptr;

    volatile bool running_ = false;
    volatile bool wakeEnabled_ = true;
    volatile bool mnPaused_ = false;
    volatile bool mnCleanPending_ = false;
    volatile bool vadResetPending_ = false;
    volatile BaseType_t detectCore_ = 1;
    volatile bool detectExitRequested_ = false;
    volatile bool detectExited_ = false;

    AudioFrameCallback frameCb_ = nullptr;
    void *frameCbCtx_ = nullptr;

    char wnWord1_[32] = {0};
    char wnWord2_[32] = {0};
};
