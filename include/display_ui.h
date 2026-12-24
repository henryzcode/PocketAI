#pragma once

#include <stdint.h>
#include <string>
#include <vector>

enum class FaceMode : uint8_t {
    NEUTRAL,
    LISTENING,
    THINKING,
    SPEAKING,
    HAPPY,
    SAD,
    ANGRY,
    SLEEPY,
};

class DisplayUI {
  public:
    void begin(uint8_t brightness, uint8_t rotation);

    void showBoot(const char *text = "加载中……");
    void showError(const char *line1, const char *line2 = nullptr);
    void showPairingPin(const char *pin6);
    void showArtwork(const uint16_t *rgb565, int w, int h, const char *caption = nullptr);
    void clearOverlay();
    bool isOverlayActive() const { return overlayActive_; }

    void setFaceMode(FaceMode mode);
    FaceMode faceMode() const { return faceMode_; }
    void setStatus(const std::string &status);
    void setSubtitle(const std::string &text);
    void clearSubtitle();

    void startAssistantStream();
    void appendAssistantStream(const std::string &delta);
    void tickStream(uint32_t nowMs, uint32_t charDelayMs);
    void finishAssistantStream();
    bool hasPendingStream() const { return !streamQueue_.empty(); }

    void tickAnimation(uint32_t nowMs);
    void renderFrame();

    void setBacklight(uint8_t level);
    void sleepScreen();
    void wakeScreen();
    bool isScreenSleeping() const { return screenSleeping_; }

  private:
    void drawFace(int &outBoxX, int &outBoxY, int &outBoxW, int &outBoxH);
    void renderFaceOnly();
    void drawSubtitleStrip();
    void renderSubtitleOnly();
    std::vector<std::string> wrapUtf8(const std::string &text, int maxWidthPx);
    uint32_t nextRandom();
    void stepAnimation();

    FaceMode faceMode_ = FaceMode::NEUTRAL;
    std::string statusText_ = "待机";
    std::string subtitleText_;
    bool hasSubtitle_ = false;

    bool streaming_ = false;
    std::string streamQueue_;
    uint32_t lastCharMs_ = 0;
    uint32_t lastRenderMs_ = 0;
    bool dirty_ = false;

    // RoboEyes-inspired animation state (reference: pocket_oled_display.cc)
    uint32_t lastAnimMs_ = 0;
    uint32_t animTick_ = 0;
    uint32_t rngState_ = 0x57414C4C;
    uint32_t nextBlinkTick_ = 40;
    uint32_t blinkUntilTick_ = 0;
    uint32_t nextIdleTick_ = 25;
    int curLookX_ = 0;
    int curLookY_ = 0;
    int targetLookX_ = 0;
    int targetLookY_ = 0;
    int curEyeH_ = 4;

    FaceMode lastDrawnMode_ = FaceMode::NEUTRAL;
    int lastDrawnLookX_ = 999;
    int lastDrawnLookY_ = 999;
    int lastDrawnEyeH_ = -1;
    bool lastDrawnBlink_ = false;
    int lastDrawnAnimX_ = 999;
    int lastDrawnAnimY_ = 999;

    bool faceVisible_ = false;
    bool fullFrameValid_ = false;
    int lastFaceBoxX_ = 0;
    int lastFaceBoxY_ = 0;
    int lastFaceBoxW_ = 0;
    int lastFaceBoxH_ = 0;
    bool overlayActive_ = false;
    uint8_t baseBrightness_ = 200;
    uint8_t curBrightness_ = 200;
    bool screenSleeping_ = false;
};
