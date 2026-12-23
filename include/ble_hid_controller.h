#pragma once

#include <stdint.h>
#include <string>

class BleHidController {
  public:
    static constexpr uint8_t MOD_LCTRL  = 0x01;
    static constexpr uint8_t MOD_LSHIFT = 0x02;
    static constexpr uint8_t MOD_LALT   = 0x04;
    static constexpr uint8_t MOD_LGUI   = 0x08;  // Command (Cmd) on iOS / macOS

    bool begin(const std::string &deviceName);
    bool isInitialized() const { return initialized_; }
    bool isConnected() const { return connected_; }

    // Keyboard primitives
    bool pressKey(uint8_t keycode, uint8_t modifiers = 0, uint32_t holdMs = 35);
    bool pressNamedKey(const std::string &keyName, uint8_t modifiers = 0);
    bool typeText(const std::string &asciiText, bool pressEnter = false);

    // Consumer / media keys
    bool volumeUp(int repeat = 1);
    bool volumeDown(int repeat = 1);
    bool mute();
    bool playPause();
    bool nextTrack();
    bool prevTrack();
    bool brightnessUp(int repeat = 1);
    bool brightnessDown(int repeat = 1);

    // Mouse primitives (works on iPhone with AssistiveTouch enabled)
    bool mouseMove(int dx, int dy);
    bool mouseClick(bool rightButton = false, bool doubleClick = false);
    bool mouseDrag(int dx, int dy);
    bool mouseScroll(int ticks);  // positive = scroll up, negative = scroll down

    // High-level iPhone / iOS shortcuts
    bool goHome();
    bool goBack();
    bool openAppSwitcher();
    bool openSpotlight();
    bool lockScreen();
    bool wakeScreen();
    bool takeScreenshot();
    bool openApp(const std::string &appName);
    bool openUrl(const std::string &url);

  private:
    bool sendKeyboardReport(uint8_t modifiers, const uint8_t keys[6]);
    bool releaseAllKeys();
    bool sendMouseReport(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel);
    bool sendConsumerBit(uint8_t bitMask, int repeat = 1);

    static bool asciiToHid(char c, uint8_t &outKey, uint8_t &outMod);
    static uint8_t namedKeyToHid(const std::string &name);
    static std::string mapAppForSpotlight(const std::string &appName);

    bool initialized_ = false;
    volatile bool connected_ = false;
};
