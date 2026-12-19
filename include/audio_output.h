#pragma once

#include <driver/i2s_std.h>
#include <stddef.h>
#include <stdint.h>

using PlaybackProgressCallback = void (*)(size_t playedSamples, size_t totalSamples, void *ctx);

class AudioOutput {
  public:
    bool begin(uint32_t sampleRate = 24000, int volumePercent = 65);
    void end();

    bool setSampleRate(uint32_t sampleRate);
    void setVolume(int volumePercent);
    uint32_t sampleRate() const { return sampleRate_; }
    bool isReady() const { return txHandle_ != nullptr; }

    void requestStop() { stopRequested_ = true; }
    void clearStop() { stopRequested_ = false; }
    bool isStopRequested() const { return stopRequested_; }

    size_t writePcm16(const int16_t *samples, size_t count, uint32_t timeoutMs = 1000);
    bool playPcmBuffer(const int16_t *samples, size_t count,
                       PlaybackProgressCallback progressCb = nullptr, void *cbCtx = nullptr);
    void writeSilenceMs(uint32_t durationMs);
    void playWakeChime();

  private:
    void playTone(float freqHz, uint32_t durationMs, float amplitude);

    i2s_chan_handle_t txHandle_ = nullptr;
    uint32_t sampleRate_ = 24000;
    float volScale_ = 0.65f;
    volatile bool stopRequested_ = false;
};
