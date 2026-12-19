#pragma once

#include <driver/i2s_std.h>
#include <stddef.h>
#include <stdint.h>

class AudioInput {
  public:
    bool begin(uint32_t sampleRate, uint8_t gainShift, bool hpfEnabled = true);
    void end();

    size_t readPcm16(int16_t *dst, size_t samples, uint32_t timeoutMs = 200);

  private:
    i2s_chan_handle_t rxHandle_ = nullptr;
    int32_t *rawBuf_ = nullptr;
    size_t rawBufSamples_ = 0;
    int32_t dcOffsetQ8_ = 0;
    float hpfPrevX_ = 0.0f;
    float hpfPrevY_ = 0.0f;
    uint8_t gainShift_ = 14;
    bool hpfEnabled_ = true;
};
