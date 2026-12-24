#include "display_ui.h"
#include "pin_font_aa.h"
#include "pins.h"
#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <algorithm>

namespace {

class PocketLGFX : public lgfx::LGFX_Device {
    lgfx::Panel_ST7789 _panel;
    lgfx::Bus_SPI _bus;
    lgfx::Light_PWM _light;

  public:
    PocketLGFX() {
        {
            auto cfg = _bus.config();
            cfg.spi_host = SPI2_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = 40000000;
            cfg.freq_read = 16000000;
            cfg.spi_3wire = true;
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = pins::LCD_SCL;
            cfg.pin_mosi = pins::LCD_SDA;
            cfg.pin_miso = -1;
            cfg.pin_dc = pins::LCD_DC;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }

        {
            auto cfg = _panel.config();
            cfg.pin_cs = pins::LCD_CS;
            cfg.pin_rst = pins::LCD_RST;
            cfg.pin_busy = -1;
            cfg.panel_width = pins::LCD_WIDTH;
            cfg.panel_height = pins::LCD_HEIGHT;
            cfg.offset_x = 0;
            cfg.offset_y = 0;
            cfg.offset_rotation = 0;
            cfg.dummy_read_pixel = 8;
            cfg.dummy_read_bits = 1;
            cfg.readable = false;
            cfg.invert = true;
            cfg.rgb_order = false;
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            _panel.config(cfg);
        }

        {
            auto cfg = _light.config();
            cfg.pin_bl = pins::LCD_BL;
            cfg.invert = false;
            cfg.freq = 44100;
            cfg.pwm_channel = 7;
            _light.config(cfg);
            _panel.setLight(&_light);
        }

        setPanel(&_panel);
    }
};

PocketLGFX tft;
LGFX_Sprite canvas(&tft);
bool spriteReady = false;

// Pure monochrome OLED-style palette (reference: pocket_oled_display.cc)
constexpr uint16_t COL_BG    = 0x0000;
constexpr uint16_t COL_WHITE = 0xFFFF;
constexpr uint16_t COL_MUTED = 0xAD55;

// 240x240 layout: upper 182 px animated robot eyes, lower 58 px clean subtitle/status
constexpr uint32_t ANIM_PERIOD_MS = 50;  // 20 fps smooth AA eyes via dirty-rect partial SPI push
constexpr int FACE_H              = 182;
constexpr int EYE_W               = 74;
constexpr int EYE_H               = 72;
constexpr int EYE_GAP             = 24;
constexpr int EYE_RADIUS          = 18;
constexpr int MAX_LOOK_X          = 16;
constexpr int MAX_LOOK_Y          = 10;
constexpr int SUBTITLE_TOP        = 188;
constexpr int SUBTITLE_LINE_H     = 22;
constexpr int SUBTITLE_MAX_W      = 224;

int easeStep(int current, int target) {
    const int delta = target - current;
    if (delta == 0) {
        return current;
    }
    if (delta > 0) {
        const int step = std::max(1, (delta + 2) / 3);
        return std::min(target, current + step);
    }
    const int step = std::min(-1, (delta - 2) / 3);
    return std::max(target, current + step);
}

size_t utf8CharLen(unsigned char c) {
    if ((c & 0x80) == 0x00) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

uint32_t decodeUtf8(const std::string &s, size_t pos, size_t len) {
    const unsigned char c0 = static_cast<unsigned char>(s[pos]);
    if (len == 1) return c0;
    if (len == 2) {
        return ((c0 & 0x1F) << 6) | (static_cast<unsigned char>(s[pos + 1]) & 0x3F);
    }
    if (len == 3) {
        return ((c0 & 0x0F) << 12) |
               ((static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[pos + 2]) & 0x3F);
    }
    if (len == 4) {
        return ((c0 & 0x07) << 18) |
               ((static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 12) |
               ((static_cast<unsigned char>(s[pos + 2]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[pos + 3]) & 0x3F);
    }
    return 0;
}

std::string sanitizeForFont(const std::string &text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;

    while (i < text.size()) {
        size_t len = utf8CharLen(static_cast<unsigned char>(text[i]));
        if (i + len > text.size()) {
            break;
        }
        const uint32_t cp = decodeUtf8(text, i, len);

        if (cp == '\n' || cp == '\t' || cp == 0x00A0 || cp == 0x3000) {
            out.push_back(' ');
        } else if (cp < 0x20 || cp == 0x7F || cp == 0xFEFF) {
            // Skip control / BOM bytes
        } else if (cp == 0x2026) {
            out += "...";
        } else if (cp == 0x2014 || cp == 0x2013) {
            out.push_back('-');
        } else if (cp == 0x00B7 || cp == 0x2022) {
            out.push_back('.');
        } else if (cp == 0x201C || cp == 0x201D) {
            out.push_back('"');
        } else if (cp == 0x2018 || cp == 0x2019) {
            out.push_back('\'');
        } else if (cp == 0x300C || cp == 0x300E) {
            out.push_back('[');
        } else if (cp == 0x300D || cp == 0x300F) {
            out.push_back(']');
        } else if (cp <= 0xFFFF) {
            lgfx::FontMetrics fm;
            fonts::efontCN_16.getDefaultMetric(&fm);
            if (fonts::efontCN_16.updateFontMetric(&fm, static_cast<uint16_t>(cp))) {
                out.append(text, i, len);
            } else if (cp >= 0xFF01 && cp <= 0xFF5E) {
                out.push_back(static_cast<char>(cp - 0xFEE0));
            }
        }
        i += len;
    }
    return out;
}

// Fast O(perimeter) edge-only anti-aliasing helpers (sub-millisecond on ESP32-S3 RAM sprite)
void drawSmoothFilledRoundRect(lgfx::LovyanGFX &g, int x, int y, int w, int h, int r, uint16_t col) {
    if (w <= 0 || h <= 0) {
        return;
    }
    if (!spriteReady || r <= 1 || h <= 3) {
        g.fillRoundRect(x, y, w, h, r, col);
        return;
    }
    g.fillSmoothRoundRect(x, y, w, h, r, col);
}

void drawSmoothBorderRoundRect(lgfx::LovyanGFX &g, int x, int y, int w, int h, int r,
                               int thickness, uint16_t borderCol, uint16_t fillCol) {
    if (!spriteReady || r <= 1) {
        g.drawRoundRect(x, y, w, h, r, borderCol);
        return;
    }
    g.fillSmoothRoundRect(x, y, w, h, r, borderCol);
    const int innerR = std::max(0, r - thickness);
    g.fillSmoothRoundRect(x + thickness, y + thickness, w - thickness * 2, h - thickness * 2,
                          innerR, fillCol);
}

// Pure integer 16.16 fixed-point analytic anti-aliased slanted eyelid mask (~35 us per pair)
void drawSmoothSlantedEyelid(lgfx::LovyanGFX &g, int x0, int x1, int topY, int yLeft, int yRight) {
    if (x1 <= x0) {
        return;
    }
    const int span = x1 - x0;
    int32_t yFixed = (yLeft << 16);
    const int32_t dyFixed = ((yRight - yLeft) << 16) / span;
    g.startWrite();
    for (int x = x0; x <= x1; ++x) {
        const int floorY = yFixed >> 16;
        const int solidH = floorY - topY;
        if (solidH > 0) {
            g.drawFastVLine(x, topY, solidH, COL_BG);
        }
        if (spriteReady) {
            const uint8_t alpha = static_cast<uint8_t>((yFixed >> 8) & 0xFF);
            if (alpha > 8) {
                g.fillRectAlpha(x, floorY, 1, 1, alpha, COL_BG);
            }
        }
        yFixed += dyFixed;
    }
    g.endWrite();
}

// 16-level anti-aliased RGB565 palettes on pure black background (zero runtime math)
constexpr uint16_t kWhitePal16[16] = {
    0x0000, 0x10A2, 0x2104, 0x31A6, 0x4208, 0x52AA, 0x630C, 0x73AE,
    0x8430, 0x9CD3, 0xAD55, 0xBDF7, 0xCE79, 0xDF1B, 0xEF7D, 0xFFFF,
};
constexpr uint16_t kMutedPal16[16] = {
    0x0000, 0x0861, 0x18C3, 0x2104, 0x3166, 0x39C7, 0x4208, 0x528A,
    0x5AEC, 0x6B4D, 0x73AE, 0x7BF0, 0x8C71, 0x94B2, 0xA514, 0xAD55,
};

void drawGlyph4(lgfx::LovyanGFX &g, const pin_aa::Glyph4 &gl, int x, int y,
                const uint16_t palette[16]) {
    const int w = gl.w;
    const int h = gl.h;
    const int stride = (w + 1) >> 1;
    const int baseY = y + gl.yOff;
    g.startWrite();
    for (int row = 0; row < h; ++row) {
        const uint8_t *src = gl.data + row * stride;
        const int py = baseY + row;
        for (int col = 0; col < w; col += 2) {
            const uint8_t packed = src[col >> 1];
            const uint8_t a0 = packed >> 4;
            if (a0) {
                g.writePixel(x + col, py, palette[a0]);
            }
            if (col + 1 < w) {
                const uint8_t a1 = packed & 0x0F;
                if (a1) {
                    g.writePixel(x + col + 1, py, palette[a1]);
                }
            }
        }
    }
    g.endWrite();
}

}  // namespace

void DisplayUI::begin(uint8_t brightness, uint8_t rotation) {
    baseBrightness_ = brightness;
    curBrightness_ = brightness;
    screenSleeping_ = false;

    tft.init();
    tft.setRotation(rotation);
    tft.setBrightness(brightness);
    tft.fillScreen(COL_BG);

    canvas.setColorDepth(16);
    canvas.setPsram(true);
    spriteReady = canvas.createSprite(pins::LCD_WIDTH, pins::LCD_HEIGHT);
    if (spriteReady) {
        canvas.setFont(&fonts::efontCN_16);
        canvas.setTextSize(1.0f);
    }
    tft.setFont(&fonts::efontCN_16);
    tft.setTextSize(1.0f);
}

void DisplayUI::setBacklight(uint8_t level) {
    if (screenSleeping_) {
        return;
    }
    if (curBrightness_ != level) {
        curBrightness_ = level;
        tft.setBrightness(level);
    }
}

void DisplayUI::sleepScreen() {
    if (screenSleeping_) {
        return;
    }
    curBrightness_ = 0;
    tft.setBrightness(0);
    tft.writeCommand(0x28);  // ST7789 DISPOFF
    tft.sleep();             // ST7789 SLPIN (0x10)
    screenSleeping_ = true;
    fullFrameValid_ = false;
}

void DisplayUI::wakeScreen() {
    if (screenSleeping_) {
        tft.wakeup();  // ST7789 SLPOUT (0x11); backlight remains 0 until frame is drawn
        delay(10);     // Allow ST7789 charge pump to stabilize cleanly
        screenSleeping_ = false;
        fullFrameValid_ = false;
        blinkUntilTick_ = 0;
        curLookX_ = 0;
        curLookY_ = 0;
        curEyeH_ = (faceMode_ == FaceMode::LISTENING) ? (EYE_H + 8) : EYE_H;
        lastDrawnEyeH_ = -1;
        dirty_ = true;
        renderFrame();
        tft.writeCommand(0x29);  // ST7789 DISPON
    }
    if (curBrightness_ != baseBrightness_) {
        curBrightness_ = baseBrightness_;
        tft.setBrightness(baseBrightness_);
    }
}

void DisplayUI::showBoot(const char *text) {
    faceVisible_ = false;
    fullFrameValid_ = false;

    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);
    g.fillScreen(COL_BG);
    g.setFont(&fonts::efontCN_16);
    g.setTextSize(1.0f);
    g.setTextColor(COL_WHITE, COL_BG);
    g.setTextDatum(middle_center);
    g.drawString((text && text[0]) ? text : "加载中……", pins::LCD_WIDTH / 2, pins::LCD_HEIGHT / 2);

    if (spriteReady) {
        canvas.pushSprite(0, 0);
    }
}

void DisplayUI::showError(const char *line1, const char *line2) {
    faceVisible_ = false;
    fullFrameValid_ = false;

    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);
    g.fillScreen(COL_BG);
    g.setFont(&fonts::efontCN_16);
    g.setTextSize(1.0f);
    g.setTextDatum(middle_center);
    g.setTextColor(COL_WHITE, COL_BG);
    g.drawString(line1 ? line1 : "初始化失败", pins::LCD_WIDTH / 2, line2 ? 106 : 120);
    if (line2) {
        g.setTextColor(COL_MUTED, COL_BG);
        g.drawString(line2, pins::LCD_WIDTH / 2, 134);
    }

    if (spriteReady) {
        canvas.pushSprite(0, 0);
    }
}

void DisplayUI::setFaceMode(FaceMode mode) {
    if (faceMode_ != mode) {
        faceMode_ = mode;
        dirty_ = true;
        if (mode != FaceMode::NEUTRAL) {
            targetLookX_ = 0;
            targetLookY_ = 0;
        }
    }
    faceVisible_ = true;
}

void DisplayUI::setStatus(const std::string &status) {
    const std::string clean = sanitizeForFont(status);
    if (statusText_ != clean) {
        statusText_ = clean;
        dirty_ = true;
    }
    faceVisible_ = true;
}

void DisplayUI::setSubtitle(const std::string &rawText) {
    const std::string clean = sanitizeForFont(rawText);
    streaming_ = false;
    streamQueue_.clear();
    subtitleText_ = clean;
    hasSubtitle_ = !clean.empty();
    faceVisible_ = true;
    renderFrame();
}

void DisplayUI::clearSubtitle() {
    streaming_ = false;
    streamQueue_.clear();
    subtitleText_.clear();
    hasSubtitle_ = false;
    if (faceVisible_) {
        renderFrame();
    }
}

void DisplayUI::startAssistantStream() {
    streaming_ = true;
    streamQueue_.clear();
    subtitleText_.clear();
    hasSubtitle_ = false;
    faceVisible_ = true;
}

void DisplayUI::appendAssistantStream(const std::string &rawDelta) {
    const std::string delta = sanitizeForFont(rawDelta);
    if (delta.empty()) {
        return;
    }
    if (!streaming_) {
        streaming_ = true;
        subtitleText_.clear();
        streamQueue_.clear();
    }
    streamQueue_ += delta;
}

void DisplayUI::tickStream(uint32_t nowMs, uint32_t charDelayMs) {
    if (!streaming_ || streamQueue_.empty()) {
        return;
    }

    if (charDelayMs == 0) {
        const bool firstPaint = !hasSubtitle_;
        subtitleText_ += streamQueue_;
        streamQueue_.clear();
        hasSubtitle_ = !subtitleText_.empty();
        dirty_ = true;
        if (firstPaint || nowMs - lastRenderMs_ >= 25) {
            renderSubtitleOnly();
        }
        return;
    }

    if (nowMs - lastCharMs_ < charDelayMs) {
        return;
    }
    lastCharMs_ = nowMs;

    size_t len = utf8CharLen(static_cast<unsigned char>(streamQueue_[0]));
    if (len > streamQueue_.size()) {
        len = streamQueue_.size();
    }
    subtitleText_.append(streamQueue_, 0, len);
    streamQueue_.erase(0, len);
    hasSubtitle_ = !subtitleText_.empty();
    dirty_ = true;
    if (nowMs - lastRenderMs_ >= 25) {
        renderSubtitleOnly();
    }
}

void DisplayUI::finishAssistantStream() {
    if (streaming_ && !streamQueue_.empty()) {
        subtitleText_ += streamQueue_;
        streamQueue_.clear();
        hasSubtitle_ = !subtitleText_.empty();
        dirty_ = true;
    }
    if (dirty_ && faceVisible_) {
        renderSubtitleOnly();
    }
    streaming_ = false;
}

uint32_t DisplayUI::nextRandom() {
    rngState_ = rngState_ * 1664525U + 1013904223U;
    return rngState_;
}

void DisplayUI::tickAnimation(uint32_t nowMs) {
    if (!faceVisible_ || screenSleeping_ || overlayActive_) {
        return;
    }
    if (nowMs - lastAnimMs_ < ANIM_PERIOD_MS) {
        return;
    }
    lastAnimMs_ = nowMs;
    stepAnimation();

    const bool blink = animTick_ < blinkUntilTick_;
    int animX = 0;
    int animY = 0;
    if (faceMode_ == FaceMode::SPEAKING) {
        static constexpr int kSpeakWave[12] = {0, 1, 2, 3, 2, 1, 0, -1, -2, -3, -2, -1};
        animY = kSpeakWave[animTick_ % 12];
    } else if (faceMode_ == FaceMode::THINKING) {
        static constexpr int kThinkWave[12] = {0, 1, 2, 2, 1, 0, -1, -2, -2, -1, 0, 0};
        animX = kThinkWave[(animTick_ / 2) % 12];
    }

    const bool eyeChanged =
        (faceMode_ != lastDrawnMode_) || (curLookX_ != lastDrawnLookX_) ||
        (curLookY_ != lastDrawnLookY_) || (curEyeH_ != lastDrawnEyeH_) ||
        (blink != lastDrawnBlink_) || (animX != lastDrawnAnimX_) ||
        (animY != lastDrawnAnimY_);

    if (eyeChanged) {
        if (!dirty_ && fullFrameValid_ && spriteReady) {
            renderFaceOnly();
        } else {
            renderFrame();
        }
    } else if (dirty_) {
        renderSubtitleOnly();
    }
}

void DisplayUI::stepAnimation() {
    ++animTick_;

    if (animTick_ >= nextBlinkTick_) {
        blinkUntilTick_ = animTick_ + 3;
        nextBlinkTick_ = animTick_ + 60 + (nextRandom() % 90);
    }
    const bool blink = animTick_ < blinkUntilTick_;

    if (animTick_ >= nextIdleTick_ && faceMode_ == FaceMode::NEUTRAL) {
        targetLookX_ = static_cast<int>(nextRandom() % (MAX_LOOK_X * 2 + 1)) - MAX_LOOK_X;
        targetLookY_ = static_cast<int>(nextRandom() % (MAX_LOOK_Y * 2 + 1)) - MAX_LOOK_Y;
        nextIdleTick_ = animTick_ + 40 + (nextRandom() % 65);
    }

    if (faceMode_ == FaceMode::LISTENING) {
        targetLookX_ = 0;
        targetLookY_ = ((animTick_ / 14) % 2 == 0) ? -3 : 1;
    } else if (faceMode_ == FaceMode::THINKING) {
        targetLookX_ = MAX_LOOK_X;
        targetLookY_ = -MAX_LOOK_Y;
    } else if (faceMode_ == FaceMode::ANGRY) {
        targetLookX_ = 0;
        targetLookY_ = 4;
    } else if (faceMode_ == FaceMode::SPEAKING || faceMode_ == FaceMode::HAPPY) {
        targetLookX_ = 0;
        targetLookY_ = 0;
    }

    curLookX_ = easeStep(curLookX_, targetLookX_);
    curLookY_ = easeStep(curLookY_, targetLookY_);

    int targetH = EYE_H;
    if (blink) {
        targetH = 4;
    } else if (faceMode_ == FaceMode::SLEEPY) {
        targetH = 14;
    } else if (faceMode_ == FaceMode::LISTENING) {
        targetH = EYE_H + 8;
    }
    curEyeH_ = easeStep(curEyeH_, targetH);
}

std::vector<std::string> DisplayUI::wrapUtf8(const std::string &text, int maxWidthPx) {
    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);
    g.setFont(&fonts::efontCN_16);
    g.setTextSize(1.0f);

    std::vector<std::string> lines;
    std::string current;
    size_t i = 0;

    while (i < text.size()) {
        size_t len = utf8CharLen(static_cast<unsigned char>(text[i]));
        if (i + len > text.size()) {
            len = text.size() - i;
        }
        std::string ch = text.substr(i, len);
        std::string candidate = current + ch;

        if (!current.empty() && g.textWidth(candidate.c_str()) > maxWidthPx) {
            lines.push_back(current);
            current = ch;
        } else {
            current = candidate;
        }
        i += len;
    }

    if (!current.empty() || lines.empty()) {
        lines.push_back(current);
    }
    return lines;
}

void DisplayUI::drawFace(int &outBoxX, int &outBoxY, int &outBoxW, int &outBoxH) {
    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);

    // 1. Animated Robot Eyes (inspired by FluxGarage RoboEyes / pocket_oled_display.cc)
    const int pairW = EYE_W * 2 + EYE_GAP;
    const int baseX = (pins::LCD_WIDTH - pairW) / 2;
    const int baseY = (FACE_H - EYE_H) / 2 + 8;
    const bool blink = animTick_ < blinkUntilTick_;

    int animX = 0;
    int animY = 0;
    if (faceMode_ == FaceMode::SPEAKING) {
        static constexpr int kSpeakWave[12] = {0, 1, 2, 3, 2, 1, 0, -1, -2, -3, -2, -1};
        animY = kSpeakWave[animTick_ % 12];
    } else if (faceMode_ == FaceMode::THINKING) {
        static constexpr int kThinkWave[12] = {0, 1, 2, 2, 1, 0, -1, -2, -2, -1, 0, 0};
        animX = kThinkWave[(animTick_ / 2) % 12];
    }

    const int leftX = baseX + curLookX_ + animX;
    const int rightX = leftX + EYE_W + EYE_GAP;
    const int eyeY = baseY + (EYE_H - curEyeH_) / 2 + curLookY_ + animY;
    const int radius = std::min(EYE_RADIUS, curEyeH_ / 2);

    lastDrawnMode_ = faceMode_;
    lastDrawnLookX_ = curLookX_;
    lastDrawnLookY_ = curLookY_;
    lastDrawnEyeH_ = curEyeH_;
    lastDrawnBlink_ = blink;
    lastDrawnAnimX_ = animX;
    lastDrawnAnimY_ = animY;

    // Anti-aliased rounded eyes (only blends ~22 edge pixels per corner, <0.1 ms total)
    drawSmoothFilledRoundRect(g, leftX, eyeY, EYE_W, curEyeH_, radius, COL_WHITE);
    drawSmoothFilledRoundRect(g, rightX, eyeY, EYE_W, curEyeH_, radius, COL_WHITE);

    // Upper anti-aliased slanted eyelids for Angry / Sad
    if (!blink && (faceMode_ == FaceMode::ANGRY || faceMode_ == FaceMode::SAD)) {
        const int drop = 24;
        if (faceMode_ == FaceMode::ANGRY) {
            drawSmoothSlantedEyelid(g, leftX - 2, leftX + EYE_W + 2, eyeY - 2, eyeY - 1, eyeY + drop);
            drawSmoothSlantedEyelid(g, rightX - 2, rightX + EYE_W + 2, eyeY - 2, eyeY + drop, eyeY - 1);
        } else {
            drawSmoothSlantedEyelid(g, leftX - 2, leftX + EYE_W + 2, eyeY - 2, eyeY + drop, eyeY - 1);
            drawSmoothSlantedEyelid(g, rightX - 2, rightX + EYE_W + 2, eyeY - 2, eyeY - 1, eyeY + drop);
        }
    }

    // Lower anti-aliased rounded smiling covers for Happy / Speaking (crescent happy eyes)
    if (!blink && (faceMode_ == FaceMode::HAPPY || faceMode_ == FaceMode::SPEAKING)) {
        const int coverH = (curEyeH_ * 55) / 100;
        const int coverY = eyeY + curEyeH_ - coverH / 2;
        const int coverR = std::min(22, coverH / 2);
        drawSmoothFilledRoundRect(g, leftX - 4, coverY, EYE_W + 8, coverH, coverR, COL_BG);
        drawSmoothFilledRoundRect(g, rightX - 4, coverY, EYE_W + 8, coverH, coverR, COL_BG);
    }

    // Tight bounding box covering both eyes + AA fringes, clamped cleanly above subtitle strip
    const int boxLeft = std::max(0, leftX - 5);
    const int boxRight = std::min(pins::LCD_WIDTH, rightX + EYE_W + 5);
    const int boxTop = std::max(0, eyeY - 4);
    const int boxBottom = std::min(FACE_H, eyeY + curEyeH_ + 4);
    outBoxX = boxLeft;
    outBoxY = boxTop;
    outBoxW = std::max(0, boxRight - boxLeft);
    outBoxH = std::max(0, boxBottom - boxTop);
}

void DisplayUI::renderFaceOnly() {
    if (screenSleeping_ || overlayActive_ || !spriteReady) {
        return;
    }
    faceVisible_ = true;
    lastRenderMs_ = millis();

    // Clear previous eye area only (zero subtitle re-layout, ~65% less SPI traffic)
    if (lastFaceBoxW_ > 0 && lastFaceBoxH_ > 0) {
        canvas.fillRect(lastFaceBoxX_, lastFaceBoxY_, lastFaceBoxW_, lastFaceBoxH_, COL_BG);
    } else {
        canvas.fillRect(0, 0, pins::LCD_WIDTH, FACE_H, COL_BG);
    }

    int curX = 0, curY = 0, curW = 0, curH = 0;
    drawFace(curX, curY, curW, curH);

    // Dirty union of previous eye rect and current eye rect
    int uLeft = curX;
    int uTop = curY;
    int uRight = curX + curW;
    int uBottom = curY + curH;
    if (lastFaceBoxW_ > 0 && lastFaceBoxH_ > 0) {
        uLeft = std::min(uLeft, lastFaceBoxX_);
        uTop = std::min(uTop, lastFaceBoxY_);
        uRight = std::max(uRight, lastFaceBoxX_ + lastFaceBoxW_);
        uBottom = std::max(uBottom, lastFaceBoxY_ + lastFaceBoxH_);
    }
    uLeft = std::max(0, uLeft);
    uTop = std::max(0, uTop);
    uRight = std::min(pins::LCD_WIDTH, uRight);
    uBottom = std::min(FACE_H, uBottom);

    lastFaceBoxX_ = curX;
    lastFaceBoxY_ = curY;
    lastFaceBoxW_ = curW;
    lastFaceBoxH_ = curH;

    const int uW = uRight - uLeft;
    const int uH = uBottom - uTop;
    if (uW > 0 && uH > 0) {
        tft.setClipRect(uLeft, uTop, uW, uH);
        canvas.pushSprite(0, 0);
        tft.clearClipRect();
    }
}

void DisplayUI::renderFrame() {
    if (screenSleeping_ || overlayActive_) {
        return;
    }
    faceVisible_ = true;
    dirty_ = false;
    lastRenderMs_ = millis();

    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);

    g.fillScreen(COL_BG);

    drawFace(lastFaceBoxX_, lastFaceBoxY_, lastFaceBoxW_, lastFaceBoxH_);

    // 2. Bottom clean subtitle / status strip (pure black background, centered white text)
    drawSubtitleStrip();

    if (spriteReady) {
        canvas.pushSprite(0, 0);
        fullFrameValid_ = true;
    }
}

void DisplayUI::drawSubtitleStrip() {
    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);
    constexpr int stripTop = SUBTITLE_TOP - 4;
    g.fillRect(0, stripTop, pins::LCD_WIDTH, pins::LCD_HEIGHT - stripTop, COL_BG);

    const std::string &displayStr = hasSubtitle_ ? subtitleText_ : statusText_;
    if (displayStr.empty()) {
        return;
    }

    g.setFont(&fonts::efontCN_16);
    g.setTextSize(1.0f);
    g.setTextColor(hasSubtitle_ ? COL_WHITE : COL_MUTED, COL_BG);
    g.setTextDatum(top_center);

    auto lines = wrapUtf8(displayStr, SUBTITLE_MAX_W);
    // Keep the latest 2 lines visible so long replies scroll smoothly while speaking
    const size_t startLine = (lines.size() > 2) ? (lines.size() - 2) : 0;
    const size_t shown = lines.size() - startLine;
    const int startY = (shown == 1) ? (SUBTITLE_TOP + 12) : SUBTITLE_TOP;

    for (size_t i = 0; i < shown; ++i) {
        g.drawString(lines[startLine + i].c_str(), pins::LCD_WIDTH / 2,
                     startY + static_cast<int>(i) * SUBTITLE_LINE_H);
    }
}

void DisplayUI::renderSubtitleOnly() {
    if (screenSleeping_ || overlayActive_) {
        return;
    }
    if (!fullFrameValid_) {
        renderFrame();
        return;
    }
    faceVisible_ = true;
    dirty_ = false;
    lastRenderMs_ = millis();

    drawSubtitleStrip();

    if (spriteReady) {
        constexpr int stripTop = SUBTITLE_TOP - 4;
        tft.setClipRect(0, stripTop, pins::LCD_WIDTH, pins::LCD_HEIGHT - stripTop);
        canvas.pushSprite(0, 0);
        tft.clearClipRect();
    }
}

void DisplayUI::showPairingPin(const char *pin6) {
    if (!pin6 || pin6[0] == '\0') return;
    wakeScreen();
    overlayActive_ = true;
    faceVisible_ = false;
    fullFrameValid_ = false;
    dirty_ = false;

    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);
    g.fillScreen(COL_BG);

    // Subtle anti-aliased rounded frame keeping generous outer + inner padding
    constexpr int FRAME_PAD = 12;
    drawSmoothBorderRoundRect(g, FRAME_PAD, FRAME_PAD, pins::LCD_WIDTH - FRAME_PAD * 2,
                              pins::LCD_HEIGHT - FRAME_PAD * 2, 18, 2, 0x39E7, COL_BG);

    // 16-level FreeType anti-aliased Chinese header label ("手机配对码")
    const int hdrX = (pins::LCD_WIDTH - pin_aa::kHeaderLabel.w) / 2;
    drawGlyph4(g, pin_aa::kHeaderLabel, hdrX, 22, kMutedPal16);

    // Extract digits and split into two balanced 3-digit rows using 16-level AA NotoSans-Bold glyphs
    std::string digits;
    for (const char *p = pin6; *p != '\0' && digits.size() < 6; ++p) {
        if (*p >= '0' && *p <= '9') {
            digits.push_back(*p);
        }
    }
    if (digits.empty()) {
        if (spriteReady) canvas.pushSprite(0, 0);
        return;
    }

    auto drawDigitRow = [&](const std::string &row, int topY) {
        constexpr int kGap = 12;
        const int n = static_cast<int>(row.size());
        const int totalW = n * pin_aa::DIGIT_CELL_W + (n - 1) * kGap;
        int curX = (pins::LCD_WIDTH - totalW) / 2;
        for (char c : row) {
            const pin_aa::Glyph4 &gl = pin_aa::kDigits[c - '0'];
            const int gx = curX + (pin_aa::DIGIT_CELL_W - gl.w) / 2;
            drawGlyph4(g, gl, gx, topY, kWhitePal16);
            curX += pin_aa::DIGIT_CELL_W + kGap;
        }
    };

    if (digits.size() <= 3) {
        const int singleY = 44 + (pins::LCD_HEIGHT - 56 - pin_aa::DIGIT_CELL_H) / 2;
        drawDigitRow(digits, singleY);
    } else {
        drawDigitRow(digits.substr(0, 3), 52);
        drawDigitRow(digits.substr(3), 137);
    }

    if (spriteReady) {
        canvas.pushSprite(0, 0);
    }
}

void DisplayUI::showArtwork(const uint16_t *rgb565, int w, int h, const char *caption) {
    if (!rgb565 || w <= 0 || h <= 0) return;
    wakeScreen();
    overlayActive_ = true;
    faceVisible_ = false;
    fullFrameValid_ = false;
    dirty_ = false;

    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);
    g.fillScreen(COL_BG);

    const int drawW = std::min(w, pins::LCD_WIDTH - 28);
    const int drawH = std::min(h, pins::LCD_HEIGHT - 56);
    const int x = (pins::LCD_WIDTH - drawW) / 2;
    const int y = (caption && caption[0]) ? 16 : ((pins::LCD_HEIGHT - drawH) / 2);

    drawSmoothBorderRoundRect(g, x - 3, y - 3, drawW + 6, drawH + 6, 8, 2, 0x39E7, COL_BG);
    g.setSwapBytes(false);
    g.pushImage(x, y, w, h, rgb565);

    if (caption && caption[0] != '\0') {
        const std::string clean = sanitizeForFont(caption);
        g.setFont(&fonts::efontCN_16);
        g.setTextSize(1.0f);
        g.setTextColor(COL_WHITE, COL_BG);
        g.setTextDatum(top_center);
        auto lines = wrapUtf8(clean, SUBTITLE_MAX_W);
        const int capTop = std::min(y + drawH + 10, pins::LCD_HEIGHT - 44);
        const size_t maxLines = std::min<size_t>(2, lines.size());
        for (size_t i = 0; i < maxLines; ++i) {
            g.drawString(lines[i].c_str(), pins::LCD_WIDTH / 2,
                         capTop + static_cast<int>(i) * SUBTITLE_LINE_H);
        }
    }

    if (spriteReady) {
        canvas.pushSprite(0, 0);
    }
}

void DisplayUI::clearOverlay() {
    if (!overlayActive_) return;
    overlayActive_ = false;
    renderFrame();
}
