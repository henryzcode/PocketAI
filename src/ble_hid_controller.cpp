#include "ble_hid_controller.h"
#include <Arduino.h>
#include <BLE.h>
#include <hid/BLEHIDDevice.h>
#include <hid/HIDTypes.h>
#include <algorithm>
#include <cctype>
#include <cstring>

namespace {

constexpr uint8_t REPORT_ID_KB       = 1;
constexpr uint8_t REPORT_ID_MOUSE    = 2;
constexpr uint8_t REPORT_ID_CONSUMER = 3;

constexpr uint8_t CONSUMER_VOLUME_UP       = (1 << 0);
constexpr uint8_t CONSUMER_VOLUME_DOWN     = (1 << 1);
constexpr uint8_t CONSUMER_MUTE            = (1 << 2);
constexpr uint8_t CONSUMER_PLAY_PAUSE      = (1 << 3);
constexpr uint8_t CONSUMER_NEXT_TRACK      = (1 << 4);
constexpr uint8_t CONSUMER_PREV_TRACK      = (1 << 5);
constexpr uint8_t CONSUMER_BRIGHTNESS_UP   = (1 << 6);
constexpr uint8_t CONSUMER_BRIGHTNESS_DOWN = (1 << 7);

// Composite HID Report Descriptor: Keyboard (ID 1) + Mouse (ID 2) + Consumer Media (ID 3)
// clang-format off
const uint8_t kCompositeReportMap[] = {
    // Collection 1: Keyboard (Report ID 1)
    USAGE_PAGE(1),      0x01,  // Generic Desktop
    USAGE(1),           0x06,  // Keyboard
    COLLECTION(1),      0x01,  // Application
    REPORT_ID(1),       REPORT_ID_KB,

    USAGE_PAGE(1),      0x07,  // Keyboard/Keypad
    USAGE_MINIMUM(1),   0xE0,  // Left Control
    USAGE_MAXIMUM(1),   0xE7,  // Right GUI
    LOGICAL_MINIMUM(1), 0x00,
    LOGICAL_MAXIMUM(1), 0x01,
    REPORT_SIZE(1),     0x01,
    REPORT_COUNT(1),    0x08,
    HIDINPUT(1),        0x02,  // Data, Variable, Absolute

    REPORT_COUNT(1),    0x01,
    REPORT_SIZE(1),     0x08,
    HIDINPUT(1),        0x01,  // Constant (reserved)

    REPORT_COUNT(1),    0x06,
    REPORT_SIZE(1),     0x08,
    LOGICAL_MINIMUM(1), 0x00,
    LOGICAL_MAXIMUM(1), 0x65,
    USAGE_PAGE(1),      0x07,
    USAGE_MINIMUM(1),   0x00,
    USAGE_MAXIMUM(1),   0x65,
    HIDINPUT(1),        0x00,  // Data, Array
    END_COLLECTION(0),

    // Collection 2: Mouse (Report ID 2)
    USAGE_PAGE(1),      0x01,  // Generic Desktop
    USAGE(1),           0x02,  // Mouse
    COLLECTION(1),      0x01,  // Application
    REPORT_ID(1),       REPORT_ID_MOUSE,
    USAGE(1),           0x01,  // Pointer
    COLLECTION(1),      0x00,  // Physical

    USAGE_PAGE(1),      0x09,  // Button
    USAGE_MINIMUM(1),   0x01,
    USAGE_MAXIMUM(1),   0x03,
    LOGICAL_MINIMUM(1), 0x00,
    LOGICAL_MAXIMUM(1), 0x01,
    REPORT_SIZE(1),     0x01,
    REPORT_COUNT(1),    0x03,
    HIDINPUT(1),        0x02,  // Data, Variable, Absolute

    REPORT_SIZE(1),     0x05,
    REPORT_COUNT(1),    0x01,
    HIDINPUT(1),        0x01,  // Padding

    USAGE_PAGE(1),      0x01,  // Generic Desktop
    USAGE(1),           0x30,  // X
    USAGE(1),           0x31,  // Y
    LOGICAL_MINIMUM(1), 0x81,  // -127
    LOGICAL_MAXIMUM(1), 0x7F,  // 127
    REPORT_SIZE(1),     0x08,
    REPORT_COUNT(1),    0x02,
    HIDINPUT(1),        0x06,  // Data, Variable, Relative

    USAGE(1),           0x38,  // Wheel
    LOGICAL_MINIMUM(1), 0x81,  // -127
    LOGICAL_MAXIMUM(1), 0x7F,  // 127
    REPORT_SIZE(1),     0x08,
    REPORT_COUNT(1),    0x01,
    HIDINPUT(1),        0x06,  // Data, Variable, Relative

    END_COLLECTION(0),
    END_COLLECTION(0),

    // Collection 3: Consumer Control (Report ID 3 — 8 media/brightness bits)
    USAGE_PAGE(1),      0x0C,  // Consumer
    USAGE(1),           0x01,  // Consumer Control
    COLLECTION(1),      0x01,  // Application
    REPORT_ID(1),       REPORT_ID_CONSUMER,

    LOGICAL_MINIMUM(1), 0x00,
    LOGICAL_MAXIMUM(1), 0x01,
    REPORT_SIZE(1),     0x01,
    REPORT_COUNT(1),    0x08,
    USAGE(1),           0xE9,  // Volume Up
    USAGE(1),           0xEA,  // Volume Down
    USAGE(1),           0xE2,  // Mute
    USAGE(1),           0xCD,  // Play/Pause
    USAGE(1),           0xB5,  // Next Track
    USAGE(1),           0xB6,  // Previous Track
    USAGE(1),           0x6F,  // Brightness Increment
    USAGE(1),           0x70,  // Brightness Decrement
    HIDINPUT(1),        0x02,  // Data, Variable, Absolute
    END_COLLECTION(0),
};
// clang-format on

struct __attribute__((packed)) KeyboardReport {
    uint8_t modifiers;
    uint8_t reserved;
    uint8_t keys[6];
};

struct __attribute__((packed)) MouseReport {
    uint8_t buttons;
    int8_t x;
    int8_t y;
    int8_t wheel;
};

struct __attribute__((packed)) ConsumerReport {
    uint8_t buttons;
};

BLECharacteristic gInputKeyboard;
BLECharacteristic gInputMouse;
BLECharacteristic gInputConsumer;
volatile bool *gConnectedPtr = nullptr;

std::string toLowerCopy(const std::string &in) {
    std::string out = in;
    for (char &c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

}  // namespace

bool BleHidController::begin(const std::string &deviceName) {
    if (initialized_) {
        return true;
    }

    const std::string name = deviceName.empty() ? "PocketAI" : deviceName;
    BTStatus status = BLE.begin(name.c_str());
    if (!status) {
        Serial.printf("[BLE-HID] BLE.begin failed: %s\n", status.toString());
        return false;
    }

    // Just Works bonding + LE Secure Connections (required by iOS HOGP)
    BLESecurity sec = BLE.getSecurity();
    sec.setIOCapability(BLEIOCapability::NoInputNoOutput);
    sec.setAuthenticationMode(true, false, true);

    gConnectedPtr = &connected_;

    BLEServer server = BLE.createServer();
    server.onConnect([](BLEServer, const BLEConnInfo &conn) {
        Serial.printf("[BLE-HID] Connected: %s\n", conn.getAddress().toString().c_str());
        if (gConnectedPtr) *gConnectedPtr = true;
    });
    server.onDisconnect([](BLEServer, const BLEConnInfo &, uint8_t reason) {
        Serial.printf("[BLE-HID] Disconnected (reason=0x%02X), re-advertising\n", reason);
        if (gConnectedPtr) *gConnectedPtr = false;
        BLE.startAdvertising();
    });

    BLEHIDDevice hid(server);
    hid.manufacturer("PocketAI");
    // USB-IF Apple VID (0x05AC) improves iOS HID composite keyboard+mouse recognition
    hid.pnp(0x02, 0x05AC, 0x820A, 0x0100);
    hid.hidInfo(0x00, 0x03);  // RemoteWake | NormallyConnectable
    hid.reportMap(kCompositeReportMap, sizeof(kCompositeReportMap));

    gInputKeyboard = hid.inputReport(REPORT_ID_KB);
    gInputMouse = hid.inputReport(REPORT_ID_MOUSE);
    gInputConsumer = hid.inputReport(REPORT_ID_CONSUMER);

    server.start();
    hid.setBatteryLevel(100);

    BLEAdvertising adv = BLE.getAdvertising();
    // Use HID_KEYBOARD appearance (0x03C1) so iPhone Settings -> Bluetooth always lists it,
    // while the composite report map still exposes Keyboard + Mouse + Consumer Media.
    adv.setAppearance(BLE_APPEARANCE_HID_KEYBOARD);
    adv.setName(name.c_str());
    // Put Flags + HID 0x1812 + Appearance + Name ("PocketAI", 21 B total <= 31 B) directly in primary ADV
    adv.setScanResponse(false);
    BTStatus advSt = adv.start();
    if (!advSt) {
        Serial.printf("[BLE-HID] adv.start failed: %s\n", advSt.toString());
        return false;
    }

    initialized_ = true;
    Serial.printf("[BLE-HID] Advertising as '%s' (Keyboard+Mouse+Media) | Free heap=%lu B\n",
                  name.c_str(), static_cast<unsigned long>(ESP.getFreeHeap()));
    return true;
}

bool BleHidController::sendKeyboardReport(uint8_t modifiers, const uint8_t keys[6]) {
    if (!initialized_ || !connected_) {
        return false;
    }
    KeyboardReport rpt = {};
    rpt.modifiers = modifiers;
    if (keys != nullptr) {
        memcpy(rpt.keys, keys, 6);
    }
    gInputKeyboard.setValue(reinterpret_cast<uint8_t *>(&rpt), sizeof(rpt));
    gInputKeyboard.notify();
    return true;
}

bool BleHidController::releaseAllKeys() {
    uint8_t zero[6] = {0};
    return sendKeyboardReport(0, zero);
}

bool BleHidController::sendMouseReport(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel) {
    if (!initialized_ || !connected_) {
        return false;
    }
    MouseReport rpt = {buttons, dx, dy, wheel};
    gInputMouse.setValue(reinterpret_cast<uint8_t *>(&rpt), sizeof(rpt));
    gInputMouse.notify();
    return true;
}

bool BleHidController::sendConsumerBit(uint8_t bitMask, int repeat) {
    if (!initialized_ || !connected_) {
        return false;
    }
    if (repeat < 1) repeat = 1;
    if (repeat > 15) repeat = 15;
    for (int i = 0; i < repeat; ++i) {
        ConsumerReport press = {bitMask};
        gInputConsumer.setValue(reinterpret_cast<uint8_t *>(&press), sizeof(press));
        gInputConsumer.notify();
        vTaskDelay(pdMS_TO_TICKS(45));

        ConsumerReport release = {0};
        gInputConsumer.setValue(reinterpret_cast<uint8_t *>(&release), sizeof(release));
        gInputConsumer.notify();
        if (i + 1 < repeat) {
            vTaskDelay(pdMS_TO_TICKS(60));
        }
    }
    return true;
}

bool BleHidController::pressKey(uint8_t keycode, uint8_t modifiers, uint32_t holdMs) {
    if (!initialized_ || !connected_ || keycode == 0) {
        return false;
    }
    uint8_t keys[6] = {keycode, 0, 0, 0, 0, 0};
    if (!sendKeyboardReport(modifiers, keys)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(holdMs > 0 ? holdMs : 30));
    releaseAllKeys();
    vTaskDelay(pdMS_TO_TICKS(25));
    return true;
}

bool BleHidController::pressNamedKey(const std::string &keyName, uint8_t modifiers) {
    const uint8_t code = namedKeyToHid(keyName);
    if (code == 0) {
        return false;
    }
    return pressKey(code, modifiers);
}

bool BleHidController::typeText(const std::string &asciiText, bool pressEnter) {
    if (!initialized_ || !connected_) {
        return false;
    }
    for (char c : asciiText) {
        uint8_t key = 0;
        uint8_t mod = 0;
        if (asciiToHid(c, key, mod)) {
            pressKey(key, mod, 22);
        }
    }
    if (pressEnter) {
        vTaskDelay(pdMS_TO_TICKS(40));
        pressKey(0x28, 0, 35);  // Enter
    }
    return true;
}

bool BleHidController::volumeUp(int repeat)       { return sendConsumerBit(CONSUMER_VOLUME_UP, repeat); }
bool BleHidController::volumeDown(int repeat)     { return sendConsumerBit(CONSUMER_VOLUME_DOWN, repeat); }
bool BleHidController::mute()                     { return sendConsumerBit(CONSUMER_MUTE, 1); }
bool BleHidController::playPause()                { return sendConsumerBit(CONSUMER_PLAY_PAUSE, 1); }
bool BleHidController::nextTrack()                { return sendConsumerBit(CONSUMER_NEXT_TRACK, 1); }
bool BleHidController::prevTrack()                { return sendConsumerBit(CONSUMER_PREV_TRACK, 1); }
bool BleHidController::brightnessUp(int repeat)   { return sendConsumerBit(CONSUMER_BRIGHTNESS_UP, repeat); }
bool BleHidController::brightnessDown(int repeat) { return sendConsumerBit(CONSUMER_BRIGHTNESS_DOWN, repeat); }

bool BleHidController::mouseMove(int dx, int dy) {
    if (!initialized_ || !connected_) {
        return false;
    }
    const int maxStep = 35;
    int remX = dx;
    int remY = dy;
    while (remX != 0 || remY != 0) {
        const int sx = std::max(-maxStep, std::min(maxStep, remX));
        const int sy = std::max(-maxStep, std::min(maxStep, remY));
        sendMouseReport(0x00, static_cast<int8_t>(sx), static_cast<int8_t>(sy), 0);
        remX -= sx;
        remY -= sy;
        vTaskDelay(pdMS_TO_TICKS(14));
    }
    return true;
}

bool BleHidController::mouseClick(bool rightButton, bool doubleClick) {
    if (!initialized_ || !connected_) {
        return false;
    }
    const uint8_t btn = rightButton ? 0x02 : 0x01;
    const int clicks = doubleClick ? 2 : 1;
    for (int i = 0; i < clicks; ++i) {
        sendMouseReport(btn, 0, 0, 0);
        vTaskDelay(pdMS_TO_TICKS(40));
        sendMouseReport(0x00, 0, 0, 0);
        if (i + 1 < clicks) {
            vTaskDelay(pdMS_TO_TICKS(80));
        }
    }
    return true;
}

bool BleHidController::mouseDrag(int dx, int dy) {
    if (!initialized_ || !connected_) {
        return false;
    }
    sendMouseReport(0x01, 0, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(45));

    const int maxStep = 28;
    int remX = dx;
    int remY = dy;
    while (remX != 0 || remY != 0) {
        const int sx = std::max(-maxStep, std::min(maxStep, remX));
        const int sy = std::max(-maxStep, std::min(maxStep, remY));
        sendMouseReport(0x01, static_cast<int8_t>(sx), static_cast<int8_t>(sy), 0);
        remX -= sx;
        remY -= sy;
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    vTaskDelay(pdMS_TO_TICKS(35));
    sendMouseReport(0x00, 0, 0, 0);
    return true;
}

bool BleHidController::mouseScroll(int ticks) {
    if (!initialized_ || !connected_) {
        return false;
    }
    if (ticks == 0) return true;
    const int dir = (ticks > 0) ? 1 : -1;
    int remaining = (ticks > 0) ? ticks : -ticks;
    if (remaining > 60) remaining = 60;
    while (remaining > 0) {
        const int step = std::min(remaining, 2);
        sendMouseReport(0x00, 0, 0, static_cast<int8_t>(dir * step));
        remaining -= step;
        vTaskDelay(pdMS_TO_TICKS(22));
    }
    return true;
}

bool BleHidController::goHome()          { return pressKey(0x0B, MOD_LGUI, 45); }                  // Cmd + H
bool BleHidController::goBack()          { return pressKey(0x2F, MOD_LGUI, 40); }                  // Cmd + [
bool BleHidController::openAppSwitcher() { return pressKey(0x2B, MOD_LGUI, 60); }                  // Cmd + Tab
bool BleHidController::openSpotlight()   { return pressKey(0x2C, MOD_LGUI, 45); }                  // Cmd + Space
bool BleHidController::lockScreen()      { return pressKey(0x14, MOD_LCTRL | MOD_LGUI, 50); }      // Ctrl + Cmd + Q
bool BleHidController::wakeScreen()      { return pressKey(0x2C, 0, 40); }                         // Space
bool BleHidController::takeScreenshot()  { return pressKey(0x20, MOD_LGUI | MOD_LSHIFT, 50); }     // Cmd + Shift + 3

bool BleHidController::openApp(const std::string &appName) {
    if (!initialized_ || !connected_ || appName.empty()) {
        return false;
    }
    const std::string query = mapAppForSpotlight(appName);
    if (query.empty()) {
        return false;
    }
    if (!openSpotlight()) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(420));
    // Clear any lingering Spotlight text (Cmd+A -> Backspace)
    pressKey(0x04, MOD_LGUI, 30);
    pressKey(0x2A, 0, 25);
    vTaskDelay(pdMS_TO_TICKS(50));
    typeText(query, false);
    vTaskDelay(pdMS_TO_TICKS(450));
    pressKey(0x28, 0, 40);  // Enter
    return true;
}

bool BleHidController::openUrl(const std::string &url) {
    if (!initialized_ || !connected_ || url.empty()) {
        return false;
    }
    if (!openSpotlight()) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(420));
    pressKey(0x04, MOD_LGUI, 30);
    pressKey(0x2A, 0, 25);
    vTaskDelay(pdMS_TO_TICKS(50));
    typeText(url, false);
    vTaskDelay(pdMS_TO_TICKS(450));
    pressKey(0x28, 0, 40);
    return true;
}

bool BleHidController::asciiToHid(char c, uint8_t &outKey, uint8_t &outMod) {
    outKey = 0;
    outMod = 0;
    if (c >= 'a' && c <= 'z') {
        outKey = static_cast<uint8_t>(0x04 + (c - 'a'));
        return true;
    }
    if (c >= 'A' && c <= 'Z') {
        outKey = static_cast<uint8_t>(0x04 + (c - 'A'));
        outMod = MOD_LSHIFT;
        return true;
    }
    if (c >= '1' && c <= '9') {
        outKey = static_cast<uint8_t>(0x1E + (c - '1'));
        return true;
    }
    if (c == '0') {
        outKey = 0x27;
        return true;
    }
    switch (c) {
        case '\n': case '\r': outKey = 0x28; return true;
        case '\t': outKey = 0x2B; return true;
        case ' ':  outKey = 0x2C; return true;
        case '-':  outKey = 0x2D; return true;
        case '_':  outKey = 0x2D; outMod = MOD_LSHIFT; return true;
        case '=':  outKey = 0x2E; return true;
        case '+':  outKey = 0x2E; outMod = MOD_LSHIFT; return true;
        case '[':  outKey = 0x2F; return true;
        case '{':  outKey = 0x2F; outMod = MOD_LSHIFT; return true;
        case ']':  outKey = 0x30; return true;
        case '}':  outKey = 0x30; outMod = MOD_LSHIFT; return true;
        case '\\': outKey = 0x31; return true;
        case '|':  outKey = 0x31; outMod = MOD_LSHIFT; return true;
        case ';':  outKey = 0x33; return true;
        case ':':  outKey = 0x33; outMod = MOD_LSHIFT; return true;
        case '\'': outKey = 0x34; return true;
        case '"':  outKey = 0x34; outMod = MOD_LSHIFT; return true;
        case '`':  outKey = 0x35; return true;
        case '~':  outKey = 0x35; outMod = MOD_LSHIFT; return true;
        case ',':  outKey = 0x36; return true;
        case '<':  outKey = 0x36; outMod = MOD_LSHIFT; return true;
        case '.':  outKey = 0x37; return true;
        case '>':  outKey = 0x37; outMod = MOD_LSHIFT; return true;
        case '/':  outKey = 0x38; return true;
        case '?':  outKey = 0x38; outMod = MOD_LSHIFT; return true;
        case '!':  outKey = 0x1E; outMod = MOD_LSHIFT; return true;
        case '@':  outKey = 0x1F; outMod = MOD_LSHIFT; return true;
        case '#':  outKey = 0x20; outMod = MOD_LSHIFT; return true;
        case '$':  outKey = 0x21; outMod = MOD_LSHIFT; return true;
        case '%':  outKey = 0x22; outMod = MOD_LSHIFT; return true;
        case '^':  outKey = 0x23; outMod = MOD_LSHIFT; return true;
        case '&':  outKey = 0x24; outMod = MOD_LSHIFT; return true;
        case '*':  outKey = 0x25; outMod = MOD_LSHIFT; return true;
        case '(':  outKey = 0x26; outMod = MOD_LSHIFT; return true;
        case ')':  outKey = 0x27; outMod = MOD_LSHIFT; return true;
        default: return false;
    }
}

uint8_t BleHidController::namedKeyToHid(const std::string &name) {
    const std::string k = toLowerCopy(name);
    if (k.size() == 1) {
        uint8_t code = 0, mod = 0;
        if (asciiToHid(k[0], code, mod)) return code;
    }
    if (k == "enter" || k == "return") return 0x28;
    if (k == "esc" || k == "escape") return 0x29;
    if (k == "backspace" || k == "del" || k == "delete") return 0x2A;
    if (k == "tab") return 0x2B;
    if (k == "space") return 0x2C;
    if (k == "right") return 0x4F;
    if (k == "left") return 0x50;
    if (k == "down") return 0x51;
    if (k == "up") return 0x52;
    if (k == "pageup") return 0x4B;
    if (k == "pagedown") return 0x4E;
    return 0;
}

std::string BleHidController::mapAppForSpotlight(const std::string &appName) {
    struct MapEntry {
        const char *cn;
        const char *en;
    };
    static constexpr MapEntry kMap[] = {
        {"微信", "WeChat"},
        {"支付宝", "Alipay"},
        {"抖音", "Douyin"},
        {"小红书", "Xiaohongshu"},
        {"哔哩哔哩", "bilibili"},
        {"b站", "bilibili"},
        {"淘宝", "Taobao"},
        {"美团", "Meituan"},
        {"高德地图", "Amap"},
        {"高德", "Amap"},
        {"百度地图", "Baidu Map"},
        {"网易云音乐", "NetEase"},
        {"qq音乐", "QQ Music"},
        {"设置", "Settings"},
        {"相机", "Camera"},
        {"照片", "Photos"},
        {"相册", "Photos"},
        {"音乐", "Music"},
        {"地图", "Maps"},
        {"日历", "Calendar"},
        {"天气", "Weather"},
        {"时钟", "Clock"},
        {"闹钟", "Clock"},
        {"备忘录", "Notes"},
        {"信息", "Messages"},
        {"短信", "Messages"},
        {"电话", "Phone"},
        {"浏览器", "Safari"},
        {"邮件", "Mail"},
        {"计算器", "Calculator"},
        {"指南针", "Compass"},
        {"快捷指令", "Shortcuts"},
    };

    const std::string lower = toLowerCopy(appName);
    for (const auto &e : kMap) {
        if (lower == e.cn || appName == e.cn) {
            return e.en;
        }
    }

    // Keep printable ASCII characters directly for Spotlight
    std::string ascii;
    for (char c : appName) {
        if (static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) <= 0x7E) {
            ascii.push_back(c);
        }
    }
    return ascii;
}
