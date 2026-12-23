#include "audio_output.h"
#include "pins.h"
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <math.h>
#include <string.h>

bool AudioOutput::begin(uint32_t sampleRate, int volumePercent) {
    if (txHandle_ != nullptr) {
        setVolume(volumePercent);
        return setSampleRate(sampleRate);
    }

    sampleRate_ = (sampleRate >= 8000 && sampleRate <= 48000) ? sampleRate : 24000;
    setVolume(volumePercent);
    stopRequested_ = false;

    i2s_chan_config_t chanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chanCfg.dma_desc_num = 8;
    chanCfg.dma_frame_num = 384;
    chanCfg.auto_clear = true;

    if (i2s_new_channel(&chanCfg, &txHandle_, nullptr) != ESP_OK) {
        Serial.println("[AudioOutput] i2s_new_channel failed");
        return false;
    }

    i2s_std_config_t stdCfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate_),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = static_cast<gpio_num_t>(pins::SPK_BCLK),
            .ws = static_cast<gpio_num_t>(pins::SPK_LRC),
            .dout = static_cast<gpio_num_t>(pins::SPK_DIN),
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    stdCfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;

    if (i2s_channel_init_std_mode(txHandle_, &stdCfg) != ESP_OK) {
        Serial.println("[AudioOutput] i2s_channel_init_std_mode failed");
        end();
        return false;
    }

    if (i2s_channel_enable(txHandle_) != ESP_OK) {
        Serial.println("[AudioOutput] i2s_channel_enable failed");
        end();
        return false;
    }

    writeSilenceMs(20);
    Serial.printf("[AudioOutput] MAX98357A ready | %lu Hz | vol=%d%%\n",
                  static_cast<unsigned long>(sampleRate_), static_cast<int>(volScale_ * 100.0f));
    return true;
}

void AudioOutput::end() {
    if (txHandle_ != nullptr) {
        i2s_channel_disable(txHandle_);
        i2s_del_channel(txHandle_);
        txHandle_ = nullptr;
    }
}

bool AudioOutput::setSampleRate(uint32_t sampleRate) {
    if (txHandle_ == nullptr || sampleRate < 8000 || sampleRate > 48000) {
        return false;
    }
    if (sampleRate == sampleRate_) {
        return true;
    }

    i2s_channel_disable(txHandle_);
    i2s_std_clk_config_t clkCfg = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate);
    esp_err_t err = i2s_channel_reconfig_std_clock(txHandle_, &clkCfg);
    i2s_channel_enable(txHandle_);
    if (err != ESP_OK) {
        Serial.printf("[AudioOutput] Reconfig sample rate %lu failed\n",
                      static_cast<unsigned long>(sampleRate));
        return false;
    }
    sampleRate_ = sampleRate;
    return true;
}

void AudioOutput::setVolume(int volumePercent) {
    if (volumePercent < 0) volumePercent = 0;
    if (volumePercent > 100) volumePercent = 100;
    volScale_ = static_cast<float>(volumePercent) / 100.0f;
}

size_t AudioOutput::writePcm16(const int16_t *samples, size_t count, uint32_t timeoutMs) {
    if (txHandle_ == nullptr || samples == nullptr || count == 0) {
        return 0;
    }

    int16_t scaled[512];
    size_t writtenTotal = 0;

    while (writtenTotal < count) {
        size_t chunk = count - writtenTotal;
        if (chunk > 512) chunk = 512;

        for (size_t i = 0; i < chunk; ++i) {
            int32_t s = static_cast<int32_t>(static_cast<float>(samples[writtenTotal + i]) * volScale_);
            if (s > 32767) s = 32767;
            else if (s < -32768) s = -32768;
            scaled[i] = static_cast<int16_t>(s);
        }

        size_t bytesWritten = 0;
        esp_err_t err = i2s_channel_write(
            txHandle_, scaled, chunk * sizeof(int16_t), &bytesWritten, pdMS_TO_TICKS(timeoutMs));
        if (err != ESP_OK) {
            break;
        }
        writtenTotal += bytesWritten / sizeof(int16_t);
        if (bytesWritten == 0) {
            break;
        }
    }
    return writtenTotal;
}

bool AudioOutput::playPcmBuffer(const int16_t *samples, size_t count,
                                PlaybackProgressCallback progressCb, void *cbCtx) {
    if (txHandle_ == nullptr || samples == nullptr || count == 0) {
        return false;
    }

    const UBaseType_t prevPrio = uxTaskPriorityGet(nullptr);
    if (prevPrio < 6) {
        vTaskPrioritySet(nullptr, 6);
    }

    constexpr size_t DMA_LATENCY_SAMPLES = 8 * 384;  // Matches dma_desc_num * dma_frame_num
    const size_t fadeSamples = (sampleRate_ * 5) / 1000;
    int16_t chunkBuf[256];
    size_t pos = 0;
    bool interrupted = false;

    if (progressCb != nullptr) {
        progressCb(0, count, cbCtx);
    }

    while (pos < count) {
        if (stopRequested_) {
            interrupted = true;
            size_t tail = (sampleRate_ * 3) / 1000;
            if (tail > 256) tail = 256;
            if (tail > count - pos) tail = count - pos;
            for (size_t i = 0; i < tail; ++i) {
                float env = 1.0f - (static_cast<float>(i) / static_cast<float>(tail));
                int32_t s = static_cast<int32_t>(static_cast<float>(samples[pos + i]) * volScale_ * env);
                if (s > 32767) s = 32767;
                else if (s < -32768) s = -32768;
                chunkBuf[i] = static_cast<int16_t>(s);
            }
            if (tail > 0) {
                size_t bw = 0;
                i2s_channel_write(txHandle_, chunkBuf, tail * sizeof(int16_t), &bw, pdMS_TO_TICKS(100));
            }
            break;
        }

        size_t chunk = count - pos;
        if (chunk > 256) chunk = 256;

        for (size_t i = 0; i < chunk; ++i) {
            const size_t idx = pos + i;
            float env = 1.0f;
            if (idx < fadeSamples && fadeSamples > 0) {
                env = static_cast<float>(idx) / static_cast<float>(fadeSamples);
            } else if (idx + fadeSamples > count && fadeSamples > 0) {
                env = static_cast<float>(count - idx) / static_cast<float>(fadeSamples);
            }
            int32_t s = static_cast<int32_t>(static_cast<float>(samples[idx]) * volScale_ * env);
            if (s > 32767) s = 32767;
            else if (s < -32768) s = -32768;
            chunkBuf[i] = static_cast<int16_t>(s);
        }

        size_t bytesWritten = 0;
        esp_err_t err = i2s_channel_write(
            txHandle_, chunkBuf, chunk * sizeof(int16_t), &bytesWritten, pdMS_TO_TICKS(500));
        if (err != ESP_OK || bytesWritten == 0) {
            break;
        }
        pos += bytesWritten / sizeof(int16_t);

        if (progressCb != nullptr && !stopRequested_) {
            const size_t audible = (pos > DMA_LATENCY_SAMPLES) ? (pos - DMA_LATENCY_SAMPLES) : 0;
            progressCb(audible, count, cbCtx);
        }
    }

    if (interrupted) {
        writeSilenceMs(20);
    } else {
        // Drain the queued DMA pipeline with silence while smoothly advancing audible progress to 100%
        int16_t zeros[256] = {0};
        const size_t drainTarget = (count < DMA_LATENCY_SAMPLES) ? count : DMA_LATENCY_SAMPLES;
        size_t drained = 0;
        while (drained < drainTarget && !stopRequested_) {
            size_t chunk = drainTarget - drained;
            if (chunk > 256) chunk = 256;
            size_t bw = 0;
            i2s_channel_write(txHandle_, zeros, chunk * sizeof(int16_t), &bw, pdMS_TO_TICKS(200));
            drained += chunk;
            if (progressCb != nullptr && !stopRequested_) {
                size_t audible = (pos > DMA_LATENCY_SAMPLES) ? (pos - DMA_LATENCY_SAMPLES + drained) : drained;
                if (audible > count) audible = count;
                progressCb(audible, count, cbCtx);
            }
        }
        if (stopRequested_) {
            interrupted = true;
        }
        writeSilenceMs(20);
    }

    if (prevPrio < 6) {
        vTaskPrioritySet(nullptr, prevPrio);
    }
    return !interrupted;
}

void AudioOutput::writeSilenceMs(uint32_t durationMs) {
    if (txHandle_ == nullptr || durationMs == 0) {
        return;
    }
    int16_t zeros[256] = {0};
    size_t remaining = (sampleRate_ * durationMs) / 1000;
    while (remaining > 0) {
        size_t chunk = (remaining > 256) ? 256 : remaining;
        size_t bytesWritten = 0;
        i2s_channel_write(txHandle_, zeros, chunk * sizeof(int16_t), &bytesWritten, pdMS_TO_TICKS(200));
        remaining -= chunk;
    }
}

void AudioOutput::playTone(float freqHz, uint32_t durationMs, float amplitude) {
    if (txHandle_ == nullptr || durationMs == 0) {
        return;
    }
    const size_t totalSamples = (sampleRate_ * durationMs) / 1000;
    const size_t fadeSamples = (sampleRate_ * 6) / 1000;
    const float twoPiF = 2.0f * 3.14159265f * freqHz / static_cast<float>(sampleRate_);
    const float peak = 32767.0f * amplitude;

    int16_t buf[256];
    size_t pos = 0;
    while (pos < totalSamples) {
        size_t chunk = totalSamples - pos;
        if (chunk > 256) chunk = 256;
        for (size_t i = 0; i < chunk; ++i) {
            const size_t idx = pos + i;
            float env = 1.0f;
            if (idx < fadeSamples && fadeSamples > 0) {
                env = static_cast<float>(idx) / static_cast<float>(fadeSamples);
            } else if (idx + fadeSamples > totalSamples && fadeSamples > 0) {
                env = static_cast<float>(totalSamples - idx) / static_cast<float>(fadeSamples);
            }
            buf[i] = static_cast<int16_t>(sinf(twoPiF * static_cast<float>(idx)) * peak * env);
        }
        writePcm16(buf, chunk, 300);
        pos += chunk;
    }
}

void AudioOutput::playWakeChime() {
    if (txHandle_ == nullptr) {
        return;
    }
    playTone(880.0f, 45, 0.18f);
    playTone(1174.66f, 55, 0.20f);
    writeSilenceMs(30);
}
