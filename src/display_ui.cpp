#include "display_ui.h"
#include "pins.h"
#include <LovyanGFX.hpp>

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

// Minimalist monochrome palette (black background, white text, zero blue)
constexpr uint16_t COL_BG         = 0x0000;  // #000000
constexpr uint16_t COL_TEXT       = 0xFFFF;  // #FFFFFF
constexpr uint16_t COL_MUTED      = 0xAD55;  // #AAAAAA
constexpr uint16_t COL_DIVIDER    = 0x2945;  // #282828
constexpr uint16_t COL_BUBBLE_AI  = 0x18C3;  // #181818 (left incoming bubble)
constexpr uint16_t COL_BUBBLE_USR = 0x3186;  // #303030 (right outgoing bubble)
constexpr uint16_t COL_BORDER_AI  = 0x39E7;  // #383838
constexpr uint16_t COL_BORDER_USR = 0x6B4D;  // #686868

constexpr int HEADER_H       = 26;
constexpr int FOOTER_H       = 24;
constexpr int CHAT_TOP       = HEADER_H + 4;
constexpr int CHAT_BOTTOM    = pins::LCD_HEIGHT - FOOTER_H - 4;
constexpr int LINE_H         = 19;
constexpr int BUBBLE_PAD_X   = 8;
constexpr int BUBBLE_PAD_Y   = 5;
constexpr int BUBBLE_GAP     = 7;
constexpr int BUBBLE_MARGIN  = 6;
constexpr int BUBBLE_MAX_W   = 188;
constexpr int BUBBLE_RADIUS  = 8;
constexpr int METER_Y        = pins::LCD_HEIGHT - 3;

size_t utf8CharLen(unsigned char c) {
    if ((c & 0x80) == 0x00) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

}  // namespace

void DisplayUI::begin(uint8_t brightness, uint8_t rotation) {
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

void DisplayUI::setAssistantName(const std::string &name) {
    if (!name.empty()) {
        assistantName_ = name;
    }
}

void DisplayUI::setMaxMessages(size_t maxCount) {
    maxMessages_ = (maxCount > 0) ? maxCount : 12;
}

void DisplayUI::showBoot(const char *text) {
    chatVisible_ = false;
    lastBarWidth_ = -1;

    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);
    g.fillScreen(COL_BG);
    g.setFont(&fonts::efontCN_16);
    g.setTextSize(1.0f);
    g.setTextColor(COL_TEXT, COL_BG);
    g.setTextDatum(middle_center);
    g.drawString((text && text[0]) ? text : "加载中……", pins::LCD_WIDTH / 2, pins::LCD_HEIGHT / 2);

    if (spriteReady) {
        canvas.pushSprite(0, 0);
    }
}

void DisplayUI::showError(const char *line1, const char *line2) {
    chatVisible_ = false;
    lastBarWidth_ = -1;

    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);
    g.fillScreen(COL_BG);
    g.setFont(&fonts::efontCN_16);
    g.setTextSize(1.0f);
    g.setTextDatum(middle_center);
    g.setTextColor(COL_TEXT, COL_BG);
    g.drawString(line1 ? line1 : "初始化失败", pins::LCD_WIDTH / 2, line2 ? 106 : 120);
    if (line2) {
        g.setTextColor(COL_MUTED, COL_BG);
        g.drawString(line2, pins::LCD_WIDTH / 2, 134);
    }

    if (spriteReady) {
        canvas.pushSprite(0, 0);
    }
}

void DisplayUI::addMessage(ChatRole role, const std::string &text) {
    if (text.empty()) {
        return;
    }
    if (role == ChatRole::USER && liveUserBubble_ && !messages_.empty() &&
        messages_.back().role == ChatRole::USER) {
        messages_.back().text = text;
        liveUserBubble_ = false;
        renderChat();
        return;
    }
    liveUserBubble_ = false;
    streamingBubble_ = false;
    streamQueue_.clear();
    messages_.push_back({role, text});
    if (messages_.size() > maxMessages_) {
        messages_.erase(messages_.begin());
    }
    renderChat();
}

void DisplayUI::setLiveUserMessage(const std::string &text) {
    if (text.empty()) {
        return;
    }
    if (liveUserBubble_ && !messages_.empty() && messages_.back().role == ChatRole::USER) {
        if (messages_.back().text == text) {
            return;
        }
        messages_.back().text = text;
    } else {
        streamingBubble_ = false;
        streamQueue_.clear();
        messages_.push_back({ChatRole::USER, text});
        if (messages_.size() > maxMessages_) {
            messages_.erase(messages_.begin());
        }
        liveUserBubble_ = true;
    }
    renderChat();
}

void DisplayUI::clearLiveUserMessage() {
    if (liveUserBubble_ && !messages_.empty() && messages_.back().role == ChatRole::USER) {
        messages_.pop_back();
        renderChat();
    }
    liveUserBubble_ = false;
}

void DisplayUI::appendAssistantStream(const std::string &delta) {
    if (delta.empty()) {
        return;
    }
    liveUserBubble_ = false;
    if (!streamingBubble_) {
        messages_.push_back({ChatRole::ASSISTANT, ""});
        if (messages_.size() > maxMessages_) {
            messages_.erase(messages_.begin());
        }
        streamingBubble_ = true;
    }
    streamQueue_ += delta;
}

void DisplayUI::tickStream(uint32_t nowMs, uint32_t charDelayMs) {
    if (!streamingBubble_ || streamQueue_.empty() || messages_.empty()) {
        return;
    }

    if (charDelayMs == 0) {
        messages_.back().text += streamQueue_;
        streamQueue_.clear();
        renderChat();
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
    messages_.back().text.append(streamQueue_, 0, len);
    streamQueue_.erase(0, len);
    renderChat();
}

void DisplayUI::finishAssistantStream() {
    if (streamingBubble_ && !streamQueue_.empty() && !messages_.empty()) {
        messages_.back().text += streamQueue_;
        streamQueue_.clear();
        renderChat();
    }
    streamingBubble_ = false;
}

void DisplayUI::setStatus(const std::string &headerStatus, const std::string &footerHint) {
    if (headerStatus_ == headerStatus && footerHint_ == footerHint && chatVisible_) {
        return;
    }
    headerStatus_ = headerStatus;
    footerHint_ = footerHint;
    if (chatVisible_) {
        renderChat();
    }
}

void DisplayUI::setAudioLevel(float dbFs, bool active) {
    if (!chatVisible_) {
        return;
    }

    float norm = (dbFs + 62.0f) / 45.0f;
    if (norm < 0.0f) norm = 0.0f;
    if (norm > 1.0f) norm = 1.0f;

    levelNorm_ = norm;
    levelActive_ = active;

    int width = static_cast<int>(norm * pins::LCD_WIDTH);
    if (width == lastBarWidth_) {
        return;
    }
    lastBarWidth_ = width;

    uint16_t barColor = active ? COL_TEXT : COL_MUTED;
    if (width > 0) {
        tft.fillRect(0, METER_Y, width, 3, barColor);
    }
    if (width < pins::LCD_WIDTH) {
        tft.fillRect(width, METER_Y, pins::LCD_WIDTH - width, 3, COL_BG);
    }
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
        if (text[i] == '\r') {
            ++i;
            continue;
        }
        if (text[i] == '\n') {
            lines.push_back(current);
            current.clear();
            ++i;
            continue;
        }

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

void DisplayUI::renderChat() {
    chatVisible_ = true;
    lastBarWidth_ = -1;

    lgfx::LovyanGFX &g = spriteReady ? static_cast<lgfx::LovyanGFX &>(canvas)
                                     : static_cast<lgfx::LovyanGFX &>(tft);

    g.fillScreen(COL_BG);
    g.setFont(&fonts::efontCN_16);
    g.setTextSize(1.0f);

    // 1. WhatsApp-style chat area (drawn bottom-up so latest messages stay visible)
    struct BubbleLayout {
        ChatRole role;
        std::vector<std::string> lines;
        int w;
        int h;
    };

    std::vector<BubbleLayout> layouts;
    layouts.reserve(messages_.size());
    int cursorY = CHAT_BOTTOM;

    for (int idx = static_cast<int>(messages_.size()) - 1; idx >= 0; --idx) {
        const auto &msg = messages_[idx];
        auto lines = wrapUtf8(msg.text, BUBBLE_MAX_W - BUBBLE_PAD_X * 2);

        int maxLineW = 0;
        for (const auto &line : lines) {
            int lw = g.textWidth(line.c_str());
            if (lw > maxLineW) maxLineW = lw;
        }

        int bw = maxLineW + BUBBLE_PAD_X * 2;
        if (bw < 36) bw = 36;
        if (bw > BUBBLE_MAX_W) bw = BUBBLE_MAX_W;
        int bh = static_cast<int>(lines.size()) * LINE_H + BUBBLE_PAD_Y * 2;

        int topY = cursorY - bh;
        layouts.push_back({msg.role, std::move(lines), bw, bh});
        cursorY = topY - BUBBLE_GAP;

        if (cursorY < CHAT_TOP - bh) {
            break;
        }
    }

    int drawBottomY = CHAT_BOTTOM;
    for (const auto &b : layouts) {
        int topY = drawBottomY - b.h;
        if (drawBottomY <= CHAT_TOP) {
            break;
        }

        const bool isUser = (b.role == ChatRole::USER);
        int x = isUser ? (pins::LCD_WIDTH - BUBBLE_MARGIN - b.w) : BUBBLE_MARGIN;
        uint16_t fillCol = isUser ? COL_BUBBLE_USR : COL_BUBBLE_AI;
        uint16_t edgeCol = isUser ? COL_BORDER_USR : COL_BORDER_AI;

        g.fillRoundRect(x, topY, b.w, b.h, BUBBLE_RADIUS, fillCol);
        g.drawRoundRect(x, topY, b.w, b.h, BUBBLE_RADIUS, edgeCol);

        g.setTextColor(COL_TEXT, fillCol);
        g.setTextDatum(top_left);
        int ty = topY + BUBBLE_PAD_Y + 1;
        for (const auto &line : b.lines) {
            if (ty + LINE_H > CHAT_TOP && ty < CHAT_BOTTOM) {
                g.drawString(line.c_str(), x + BUBBLE_PAD_X, ty);
            }
            ty += LINE_H;
        }

        drawBottomY = topY - BUBBLE_GAP;
    }

    // 2. Top header bar (clips any partially scrolled bubble above CHAT_TOP)
    g.fillRect(0, 0, pins::LCD_WIDTH, HEADER_H, COL_BG);
    g.drawFastHLine(0, HEADER_H - 1, pins::LCD_WIDTH, COL_DIVIDER);
    g.setTextColor(COL_TEXT, COL_BG);
    g.setTextDatum(middle_left);
    g.drawString(assistantName_.c_str(), 10, HEADER_H / 2);

    g.setTextColor(COL_MUTED, COL_BG);
    g.setTextDatum(middle_right);
    g.drawString(headerStatus_.c_str(), pins::LCD_WIDTH - 10, HEADER_H / 2);

    // 3. Bottom input/status bar (monochrome, no blue border)
    const int footerTop = pins::LCD_HEIGHT - FOOTER_H;
    g.fillRect(0, footerTop, pins::LCD_WIDTH, FOOTER_H, COL_BG);
    g.drawFastHLine(0, footerTop, pins::LCD_WIDTH, COL_DIVIDER);
    g.setTextColor(COL_MUTED, COL_BG);
    g.setTextDatum(middle_center);
    g.drawString(footerHint_.c_str(), pins::LCD_WIDTH / 2, footerTop + (FOOTER_H - 3) / 2);

    if (spriteReady) {
        canvas.pushSprite(0, 0);
    }
}
