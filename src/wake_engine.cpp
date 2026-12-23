#include "wake_engine.h"
#include <Arduino.h>
#include <esp_afe_sr_models.h>
#include <esp_heap_caps.h>
#include <esp_mn_models.h>
#include <esp_mn_speech_commands.h>
#include <esp_wn_models.h>
#include <string.h>

const char *WakeEngine::lookupPhraseDisplay(int cmdId) const {
    for (const auto &p : phrases_) {
        if (p.id == cmdId) {
            return p.display.c_str();
        }
    }
    return "小智";
}

bool WakeEngine::begin(AudioInput &audio, const AppSettings &settings) {
    if (running_) {
        return true;
    }
    audio_ = &audio;
    phrases_ = settings.wakePhrases;

    models_ = esp_srmodel_init(settings.modelPartition.c_str());
    if (models_ == nullptr || models_->num <= 0) {
        Serial.println("[WakeEngine] Failed to load SR models from partition");
        return false;
    }

    Serial.printf("[WakeEngine] Found %d model(s) in '%s'\n", models_->num, settings.modelPartition.c_str());

    afe_config_t *afeCfg = afe_config_init("M", models_, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (afeCfg == nullptr) {
        end();
        return false;
    }

    char *wnPrimary = esp_srmodel_filter(models_, ESP_WN_PREFIX, "nihaoxiaozhi");
    // Skip secondary "Hi, ESP" WakeNet9 when BLE HID is active to save ~25 KB internal DRAM
    char *wnSecondary = (settings.phoneEnabled && settings.phoneBleEnabled)
                            ? nullptr
                            : esp_srmodel_filter(models_, ESP_WN_PREFIX, "hiesp");
    if (wnPrimary == nullptr) {
        wnPrimary = esp_srmodel_filter(models_, ESP_WN_PREFIX, nullptr);
    }
    if (wnSecondary != nullptr && wnPrimary != nullptr && strcmp(wnSecondary, wnPrimary) == 0) {
        wnSecondary = nullptr;
    }

    int clampedVad = settings.vadMode;
    if (clampedVad < VAD_MODE_0) clampedVad = VAD_MODE_0;
    if (clampedVad > VAD_MODE_4) clampedVad = VAD_MODE_4;

    afeCfg->aec_init = false;
    afeCfg->se_init = false;
    afeCfg->ns_init = true;
    afeCfg->vad_init = true;
    afeCfg->vad_mode = static_cast<vad_mode_t>(clampedVad);
    afeCfg->vad_min_speech_ms = 128;
    afeCfg->vad_min_noise_ms = settings.vadMinNoiseMs;
    afeCfg->vad_energy_threshold = settings.vadEnergyThresholdDb;
    afeCfg->wakenet_init = (wnPrimary != nullptr);
    afeCfg->wakenet_model_name = wnPrimary;
    afeCfg->wakenet_model_name_2 = wnSecondary;
    afeCfg->wakenet_mode = (settings.wakenetMode == 90) ? DET_MODE_90 : DET_MODE_95;
    afeCfg->afe_ringbuf_size = 20;
    afeCfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    afeCfg->afe_perferred_core = 0;
    afeCfg->afe_perferred_priority = 4;

    afeCfg = afe_config_check(afeCfg);
    if (afeCfg == nullptr) {
        end();
        return false;
    }

    if (afeCfg->wakenet_model_name != nullptr) {
        char *w1 = esp_srmodel_get_wake_words(models_, afeCfg->wakenet_model_name);
        strncpy(wnWord1_, (w1 && w1[0]) ? w1 : afeCfg->wakenet_model_name, sizeof(wnWord1_) - 1);
    }
    if (afeCfg->wakenet_model_name_2 != nullptr) {
        char *w2 = esp_srmodel_get_wake_words(models_, afeCfg->wakenet_model_name_2);
        strncpy(wnWord2_, (w2 && w2[0]) ? w2 : afeCfg->wakenet_model_name_2, sizeof(wnWord2_) - 1);
    }

    afeHandle_ = esp_afe_handle_from_config(afeCfg);
    afeData_ = afeHandle_->create_from_config(afeCfg);
    afe_config_free(afeCfg);

    if (afeData_ == nullptr) {
        end();
        return false;
    }

    if (afeHandle_->print_pipeline != nullptr) {
        afeHandle_->print_pipeline(afeData_);
    }

    if (afeHandle_->set_vadnet_threshold != nullptr &&
        settings.vadNetThreshold >= 0.5f && settings.vadNetThreshold <= 0.9999f) {
        afeHandle_->set_vadnet_threshold(afeData_, settings.vadNetThreshold);
        Serial.printf("[WakeEngine] VadNet threshold=%.2f\n",
                      afeHandle_->get_vadnet_threshold ? afeHandle_->get_vadnet_threshold(afeData_)
                                                       : settings.vadNetThreshold);
    }

    if (afeHandle_->set_vad_energy_threshold != nullptr) {
        afeHandle_->set_vad_energy_threshold(afeData_, settings.vadEnergyThresholdDb);
        Serial.printf("[WakeEngine] VAD energy threshold=%.1f dBFS\n",
                      afeHandle_->get_vad_energy_threshold ? afeHandle_->get_vad_energy_threshold(afeData_)
                                                           : settings.vadEnergyThresholdDb);
    }

    if (settings.wakenetThreshold >= 0.4f && settings.wakenetThreshold <= 0.9999f) {
        afeHandle_->set_wakenet_threshold(afeData_, 1, settings.wakenetThreshold);
        if (wnWord2_[0]) {
            afeHandle_->set_wakenet_threshold(afeData_, 2, settings.wakenetThreshold);
        }
    }

    Serial.printf("[WakeEngine] After AFE IntHeap=%lu B\n",
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    bool hasCnMn = initChineseMultiNet(settings);
    if (!wnWord1_[0] && !hasCnMn) {
        end();
        return false;
    }

    wakeQueue_ = xQueueCreate(4, sizeof(WakeEvent));
    if (wakeQueue_ == nullptr) {
        end();
        return false;
    }

    running_ = true;
    wakeEnabled_ = true;
    mnCleanPending_ = false;
    vadResetPending_ = false;
    detectCore_ = 1;
    detectExitRequested_ = false;
    detectExited_ = false;

    BaseType_t okFeed = xTaskCreatePinnedToCoreWithCaps(
        feedTaskEntry, "sr_feed", 4096, this, 5, &feedTask_, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    BaseType_t okDetect = xTaskCreatePinnedToCoreWithCaps(
        detectTaskEntry, "sr_detect", 10240, this, 1, &detectTask_, 1,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (okFeed != pdPASS || okDetect != pdPASS) {
        end();
        return false;
    }

    Serial.printf("[WakeEngine] Ready | WN1=\"%s\" | WN2=\"%s\" | CN_MN=%s | IntHeap=%lu B\n",
                  wnWord1_[0] ? wnWord1_ : "-",
                  wnWord2_[0] ? wnWord2_ : "-",
                  hasCnMn ? "ON" : "OFF",
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    return true;
}

bool WakeEngine::initChineseMultiNet(const AppSettings &settings) {
    char *mnName = esp_srmodel_filter(models_, ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (mnName == nullptr) {
        return false;
    }

    multinet_ = esp_mn_handle_from_name(mnName);
    if (multinet_ == nullptr) {
        return false;
    }

    mnData_ = multinet_->create(mnName, settings.customWakeDurationMs);
    if (mnData_ == nullptr) {
        multinet_ = nullptr;
        return false;
    }

    if (multinet_->switch_loader_mode != nullptr) {
        model_iface_data_t *switched = multinet_->switch_loader_mode(mnData_, ESP_MN_LOAD_FROM_PSRAM);
        if (switched != nullptr) {
            mnData_ = switched;
        }
    }
    multinet_->set_det_threshold(mnData_, settings.customWakeThreshold);

    esp_mn_commands_alloc(multinet_, mnData_);
    esp_mn_commands_clear();
    for (const auto &p : phrases_) {
        esp_mn_commands_phoneme_add(p.id, p.pinyin.c_str(), p.pinyin.c_str());
    }
    esp_mn_commands_update();

    if (afeHandle_->get_fetch_chunksize(afeData_) != multinet_->get_samp_chunksize(mnData_)) {
        esp_mn_commands_free();
        multinet_->destroy(mnData_);
        mnData_ = nullptr;
        multinet_ = nullptr;
        return false;
    }

    if (multinet_->print_active_speech_commands != nullptr) {
        multinet_->print_active_speech_commands(mnData_);
    }
    return true;
}

void WakeEngine::end() {
    running_ = false;
    vTaskDelay(pdMS_TO_TICKS(50));

    if (feedTask_ != nullptr) {
        vTaskDelete(feedTask_);
        feedTask_ = nullptr;
    }
    if (detectTask_ != nullptr) {
        vTaskDelete(detectTask_);
        detectTask_ = nullptr;
    }
    if (wakeQueue_ != nullptr) {
        vQueueDelete(wakeQueue_);
        wakeQueue_ = nullptr;
    }
    if (mnData_ != nullptr && multinet_ != nullptr) {
        esp_mn_commands_free();
        multinet_->destroy(mnData_);
        mnData_ = nullptr;
        multinet_ = nullptr;
    }
    if (afeData_ != nullptr && afeHandle_ != nullptr) {
        afeHandle_->destroy(afeData_);
        afeData_ = nullptr;
    }
    if (models_ != nullptr) {
        esp_srmodel_deinit(models_);
        models_ = nullptr;
    }
}

bool WakeEngine::pollWakeEvent(WakeEvent &out) {
    if (wakeQueue_ == nullptr) {
        return false;
    }
    return xQueueReceive(wakeQueue_, &out, 0) == pdTRUE;
}

bool WakeEngine::waitWakeEvent(WakeEvent &out, uint32_t timeoutMs) {
    if (wakeQueue_ == nullptr) {
        return false;
    }
    const TickType_t ticks =
        (timeoutMs == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(timeoutMs);
    return xQueueReceive(wakeQueue_, &out, ticks) == pdTRUE;
}

bool WakeEngine::setDetectCore(BaseType_t targetCore) {
    if (!running_ || (targetCore != 0 && targetCore != 1)) {
        return false;
    }
    if (detectCore_ == targetCore && detectTask_ != nullptr) {
        return true;
    }

    if (detectTask_ != nullptr) {
        detectExited_ = false;
        detectExitRequested_ = true;
        const uint32_t t0 = millis();
        while (!detectExited_ && (millis() - t0) < 500) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (!detectExited_) {
            detectExitRequested_ = false;
            Serial.println("[WakeEngine] Timed out migrating sr_detect");
            return false;
        }
        // Let the previous core's IDLE task reclaim the deleted task stack/TCB cleanly
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    detectExitRequested_ = false;
    detectExited_ = false;
    // On Core 0 (sleep listening): prio 2 stays below afe (4) & sr_feed (5)
    // On Core 1 (active UI): prio 1 stays below loop() (2)
    const UBaseType_t prio = (targetCore == 0) ? 2 : 1;
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        detectTaskEntry, "sr_detect", 10240, this, prio, &detectTask_, targetCore,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS || detectTask_ == nullptr) {
        Serial.printf("[WakeEngine] Failed to spawn sr_detect on Core %d\n",
                      static_cast<int>(targetCore));
        return false;
    }
    detectCore_ = targetCore;
    Serial.printf("[WakeEngine] sr_detect -> Core %d (Core %d idle/sleep ready)\n",
                  static_cast<int>(targetCore), static_cast<int>(1 - targetCore));
    return true;
}

void WakeEngine::setWakeWordEnabled(bool enabled) {
    if (afeData_ == nullptr || afeHandle_ == nullptr || enabled == wakeEnabled_) {
        return;
    }
    if (enabled) {
        mnCleanPending_ = true;
        if (wnWord1_[0]) {
            afeHandle_->enable_wakenet(afeData_);
        }
    } else {
        if (wnWord1_[0]) {
            afeHandle_->disable_wakenet(afeData_);
        }
    }
    wakeEnabled_ = enabled;
}

void WakeEngine::resetVad() {
    vadResetPending_ = true;
}

void WakeEngine::setAudioFrameCallback(AudioFrameCallback cb, void *ctx) {
    frameCb_ = cb;
    frameCbCtx_ = ctx;
}

void WakeEngine::emitWake(const char *word, const char *source, float confidence, float dbFs) {
    if (wnWord1_[0]) {
        afeHandle_->disable_wakenet(afeData_);
    }
    wakeEnabled_ = false;
    vadResetPending_ = true;

    WakeEvent evt = {};
    strncpy(evt.word, word ? word : "小智", sizeof(evt.word) - 1);
    evt.source = source;
    evt.confidence = confidence;
    evt.dataVolumeDb = dbFs;
    xQueueSend(wakeQueue_, &evt, 0);
}

void WakeEngine::feedTaskEntry(void *arg) {
    static_cast<WakeEngine *>(arg)->runFeedLoop();
    vTaskDelete(nullptr);
}

void WakeEngine::detectTaskEntry(void *arg) {
    static_cast<WakeEngine *>(arg)->runDetectLoop();
    vTaskDelete(nullptr);
}

void WakeEngine::runFeedLoop() {
    const int chunkSamples = afeHandle_->get_feed_chunksize(afeData_);
    const int feedChannels = afeHandle_->get_feed_channel_num(afeData_);
    int16_t *pcmBuf = static_cast<int16_t *>(heap_caps_malloc(
        chunkSamples * feedChannels * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    if (pcmBuf == nullptr) {
        running_ = false;
        return;
    }

    while (running_) {
        size_t got = audio_->readPcm16(pcmBuf, chunkSamples, 200);
        if (got == static_cast<size_t>(chunkSamples)) {
            afeHandle_->feed(afeData_, pcmBuf);
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }

    heap_caps_free(pcmBuf);
}

void WakeEngine::runDetectLoop() {
    uint32_t mnFramesSinceClean = 0;
    uint32_t mnSilenceFrames = 0;

    while (running_ && !detectExitRequested_) {
        if (vadResetPending_) {
            vadResetPending_ = false;
            if (afeHandle_->reset_vad != nullptr) {
                afeHandle_->reset_vad(afeData_);
            }
        }

        afe_fetch_result_t *res = afeHandle_->fetch(afeData_);
        if (res == nullptr || res->ret_value == ESP_FAIL) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (frameCb_ != nullptr && res->data != nullptr && res->data_size > 0) {
            frameCb_(res->data, res->data_size / sizeof(int16_t), res->vad_state, frameCbCtx_);
        }

        if (!wakeEnabled_) {
            mnFramesSinceClean = 0;
            mnSilenceFrames = 0;
            continue;
        }

        if (mnCleanPending_ && multinet_ != nullptr && mnData_ != nullptr) {
            multinet_->clean(mnData_);
            mnCleanPending_ = false;
            mnFramesSinceClean = 0;
            mnSilenceFrames = 0;
        }

        if (res->wakeup_state == WAKENET_DETECTED) {
            const char *matched = (res->wakenet_model_index == 2 && wnWord2_[0]) ? wnWord2_ : wnWord1_;
            if (multinet_ != nullptr && mnData_ != nullptr) {
                multinet_->clean(mnData_);
                mnFramesSinceClean = 0;
                mnSilenceFrames = 0;
            }
            emitWake(matched, "WakeNet9", 1.0f, res->data_volume);
            continue;
        }

        if (multinet_ != nullptr && mnData_ != nullptr && res->data != nullptr && !mnPaused_) {
            if (res->vad_state == VAD_SILENCE) {
                ++mnSilenceFrames;
                // Proactively reset MultiNet7 during clean silence gaps (~1 s quiet after >=1.5 s window)
                // so a wake phrase never straddles an ESP_MN_STATE_TIMEOUT boundary and gets clipped
                if (mnFramesSinceClean >= 48 && mnSilenceFrames >= 32) {
                    multinet_->clean(mnData_);
                    mnFramesSinceClean = 0;
                    mnSilenceFrames = 0;
                }
            } else {
                mnSilenceFrames = 0;
            }

            ++mnFramesSinceClean;
            esp_mn_state_t mnState = multinet_->detect(mnData_, res->data);
            if (mnState == ESP_MN_STATE_DETECTED) {
                esp_mn_results_t *mnRes = multinet_->get_results(mnData_);
                int cmdId = (mnRes && mnRes->num > 0) ? mnRes->command_id[0] : 0;
                float prob = (mnRes && mnRes->num > 0) ? mnRes->prob[0] : 0.0f;
                multinet_->clean(mnData_);
                mnFramesSinceClean = 0;
                mnSilenceFrames = 0;
                emitWake(lookupPhraseDisplay(cmdId), "MultiNet7", prob, res->data_volume);
            } else if (mnState == ESP_MN_STATE_TIMEOUT) {
                multinet_->clean(mnData_);
                mnFramesSinceClean = 0;
                mnSilenceFrames = 0;
            }
            // Yield 1 ms after MultiNet7 inference so UI / IDLE task is never starved
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    detectTask_ = nullptr;
    detectExited_ = true;
}
