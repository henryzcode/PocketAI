#pragma once

namespace pins {

// ST7789 240x240 SPI Display (verified, do not modify)
constexpr int LCD_SCL    = 10;
constexpr int LCD_SDA    = 9;
constexpr int LCD_RST    = 14;
constexpr int LCD_DC     = 13;
constexpr int LCD_CS     = 12;
constexpr int LCD_BL     = 11;
constexpr int LCD_WIDTH  = 240;
constexpr int LCD_HEIGHT = 240;

// INMP441 I2S Microphone (verified, L/R -> GND left channel)
constexpr int MIC_WS  = 15;
constexpr int MIC_SCK = 16;
constexpr int MIC_SD  = 7;

// MAX98357A I2S Amplifier (reserved for future TTS output)
constexpr int SPK_LRC  = 4;
constexpr int SPK_BCLK = 5;
constexpr int SPK_DIN  = 6;

}  // namespace pins
