#include "audio_input.h"
#include "pins.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>

bool AudioInput::begin(uint32_t sampleRate, uint8_t gainShift, bool hpfEnabled) {
    if (rxHandle_ != nullptr) {
        return true;
    }
    gainShift_ = gainShift;
    hpfEnabled_ = hpfEnabled;

    i2s_chan_config_t chanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chanCfg.dma_desc_num = 6;
    chanCfg.dma_frame_num = 256;

    if (i2s_new_channel(&chanCfg, nullptr, &rxHandle_) != ESP_OK) {
        Serial.println("[AudioInput] i2s_new_channel failed");
        return false;
    }

    i2s_std_config_t stdCfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = static_cast<gpio_num_t>(pins::MIC_SCK),
            .ws = static_cast<gpio_num_t>(pins::MIC_WS),
            .dout = I2S_GPIO_UNUSED,
            .din = static_cast<gpio_num_t>(pins::MIC_SD),
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    stdCfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

    if (i2s_channel_init_std_mode(rxHandle_, &stdCfg) != ESP_OK) {
        Serial.println("[AudioInput] i2s_channel_init_std_mode failed");
        end();
        return false;
    }

    if (i2s_channel_enable(rxHandle_) != ESP_OK) {
        Serial.println("[AudioInput] i2s_channel_enable failed");
        end();
        return false;
    }

    dcOffsetQ8_ = 0;
    hpfPrevX_ = 0.0f;
    hpfPrevY_ = 0.0f;
    return true;
}

void AudioInput::end() {
    if (rxHandle_ != nullptr) {
        i2s_channel_disable(rxHandle_);
        i2s_del_channel(rxHandle_);
        rxHandle_ = nullptr;
    }
    if (rawBuf_ != nullptr) {
        heap_caps_free(rawBuf_);
        rawBuf_ = nullptr;
        rawBufSamples_ = 0;
    }
}

size_t AudioInput::readPcm16(int16_t *dst, size_t samples, uint32_t timeoutMs) {
    if (rxHandle_ == nullptr || dst == nullptr || samples == 0) {
        return 0;
    }

    if (rawBufSamples_ < samples) {
        if (rawBuf_ != nullptr) {
            heap_caps_free(rawBuf_);
        }
        rawBuf_ = static_cast<int32_t *>(
            heap_caps_malloc(samples * sizeof(int32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (rawBuf_ == nullptr) {
            rawBufSamples_ = 0;
            return 0;
        }
        rawBufSamples_ = samples;
    }

    size_t bytesRead = 0;
    esp_err_t err = i2s_channel_read(
        rxHandle_, rawBuf_, samples * sizeof(int32_t), &bytesRead, pdMS_TO_TICKS(timeoutMs));
    if (err != ESP_OK || bytesRead == 0) {
        return 0;
    }

    size_t count = bytesRead / sizeof(int32_t);
    for (size_t i = 0; i < count; ++i) {
        int32_t s = rawBuf_[i] >> gainShift_;

        if (hpfEnabled_) {
            // 1st-order high-pass filter (~80 Hz @ 16 kHz) removes DC & 50/60 Hz hum without thinning voice
            const float x = static_cast<float>(s);
            const float y = 0.969f * (hpfPrevY_ + x - hpfPrevX_);
            hpfPrevX_ = x;
            hpfPrevY_ = y;
            s = static_cast<int32_t>(y);
        } else {
            dcOffsetQ8_ += s - (dcOffsetQ8_ >> 8);
            s -= (dcOffsetQ8_ >> 8);
        }

        if (s > 32767) s = 32767;
        else if (s < -32768) s = -32768;
        dst[i] = static_cast<int16_t>(s);
    }
    return count;
}
