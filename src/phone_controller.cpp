#include "phone_controller.h"
#include "secrets_gen.h"
#include <Arduino.h>
#include <cJSON.h>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

bool isNonEmpty(const char *s) {
    return s != nullptr && s[0] != '\0';
}

std::string toLowerCopy(const std::string &in) {
    std::string out = in;
    for (char &c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string trimCopy(const std::string &in) {
    size_t s = 0;
    while (s < in.size() && (in[s] == ' ' || in[s] == '\n' || in[s] == '\r' || in[s] == '\t')) ++s;
    size_t e = in.size();
    while (e > s && (in[e - 1] == ' ' || in[e - 1] == '\n' || in[e - 1] == '\r' || in[e - 1] == '\t')) --e;
    return in.substr(s, e - s);
}

std::string jsonStr(const cJSON *obj, const char *key, const std::string &fallback = "") {
    if (!obj) return fallback;
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (item && cJSON_IsString(item) && item->valuestring) ? std::string(item->valuestring) : fallback;
}

int jsonInt(const cJSON *obj, const char *key, int fallback = 0) {
    if (!obj) return fallback;
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (item && cJSON_IsNumber(item)) ? item->valueint : fallback;
}

bool jsonBool(const cJSON *obj, const char *key, bool fallback = false) {
    if (!obj) return fallback;
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (item && cJSON_IsBool(item)) ? cJSON_IsTrue(item) : fallback;
}

uint8_t parseModifiers(const std::string &modStr) {
    const std::string m = toLowerCopy(modStr);
    uint8_t bits = 0;
    if (m.find("ctrl") != std::string::npos) bits |= BleHidController::MOD_LCTRL;
    if (m.find("shift") != std::string::npos) bits |= BleHidController::MOD_LSHIFT;
    if (m.find("alt") != std::string::npos || m.find("opt") != std::string::npos) {
        bits |= BleHidController::MOD_LALT;
    }
    if (m.find("cmd") != std::string::npos || m.find("gui") != std::string::npos ||
        m.find("meta") != std::string::npos || m.find("super") != std::string::npos) {
        bits |= BleHidController::MOD_LGUI;
    }
    return bits;
}

int namedKeyToAndroidKeycode(const std::string &name) {
    const std::string k = toLowerCopy(name);
    if (k == "enter" || k == "return") return 66;
    if (k == "backspace" || k == "del" || k == "delete") return 67;
    if (k == "esc" || k == "escape") return 111;
    if (k == "space") return 62;
    if (k == "tab") return 61;
    if (k == "up") return 19;
    if (k == "down") return 20;
    if (k == "left") return 21;
    if (k == "right") return 22;
    if (k == "home") return 3;
    if (k == "back") return 4;
    if (k == "power") return 26;
    return 0;
}

bool isSafeShellCmd(const std::string &cmd) {
    const std::string lower = toLowerCopy(cmd);
    static const char *const kBlocked[] = {
        "rm ", "rm\t", "reboot", "shutdown", "pm uninstall", "pm clear",
        "format", "dd ", "mkfs", "recovery", "wipe", "factory",
    };
    for (const char *b : kBlocked) {
        if (lower.find(b) != std::string::npos) {
            return false;
        }
    }
    return !cmd.empty();
}

}  // namespace

bool PhoneController::begin(const AppSettings &settings) {
    enabled_ = settings.phoneEnabled;
    bleEnabled_ = settings.phoneEnabled && settings.phoneBleEnabled;
    adbEnabled_ = settings.phoneEnabled && settings.phoneAdbEnabled;

    const std::string dt = toLowerCopy(settings.phoneDefaultTarget);
    if (dt == "iphone" || dt == "ios" || dt == "ble") {
        target_ = PhoneTarget::IPHONE;
    } else if (dt == "android" || dt == "adb") {
        target_ = PhoneTarget::ANDROID;
    } else {
        target_ = PhoneTarget::AUTO;
    }

    if (!enabled_) {
        Serial.println("[PhoneCtrl] Disabled in settings.json");
        return true;
    }

    if (bleEnabled_) {
        if (!ble_.begin(settings.phoneBleName)) {
            Serial.println("[PhoneCtrl] BLE HID init failed, continuing without iPhone BLE");
            bleEnabled_ = false;
        }
    }

    if (adbEnabled_) {
        uint16_t port = settings.phoneAdbPort;
        if (isNonEmpty(SECRET_ANDROID_ADB_PORT)) {
            const int envPort = atoi(SECRET_ANDROID_ADB_PORT);
            if (envPort >= 1 && envPort <= 65535) {
                port = static_cast<uint16_t>(envPort);
            }
        }
        adb_.configure(SECRET_ANDROID_ADB_HOST, port, settings.phoneAdbTimeoutMs);
        if (adb_.isConfigured()) {
            // Preload/generate persistent RSA-2048 key on loopTask (internal stack) so PSRAM workers never write NVS
            adb_.preloadKey();
        }
    }

    Serial.printf("[PhoneCtrl] Ready | target=%s | iPhone-BLE=%s | Android-ADB=%s (%s:%u)\n",
                  settings.phoneDefaultTarget.c_str(),
                  bleEnabled_ ? "ON" : "OFF",
                  isAndroidConfigured() ? "CONFIGURED" : "UNCONFIGURED",
                  isNonEmpty(SECRET_ANDROID_ADB_HOST) ? SECRET_ANDROID_ADB_HOST : "-",
                  adb_.port());
    return true;
}

std::string PhoneController::buildPromptAppendix() const {
    if (!enabled_) {
        return "";
    }
    std::string p;
    p += "\n你具备手机控制能力（iPhone通过BLE键鼠、Android通过无线ADB）。";
    p += "当前状态：iPhone蓝牙=";
    p += isIphoneConnected() ? "已连接" : "未连接";
    p += "，Android无线ADB=";
    p += isAndroidConfigured() ? "已配置" : "未配置";
    p += "，默认目标=";
    if (target_ == PhoneTarget::IPHONE) p += "iphone";
    else if (target_ == PhoneTarget::ANDROID) p += "android";
    else p += "auto";
    p += "。";
    p += "当且仅当用户明确要求操作/控制手机时，在简短中文回复末尾附带一个或多个标签："
         "<<PHONE:{\"action\":\"...\",\"target\":\"auto|iphone|android\",...}>>"
         "（普通聊天绝对不要输出此标签）。";
    p += "支持action："
         "open_app(app:英文或中文应用名), open_url(url), home, back, app_switcher, lock, wake, screenshot, "
         "volume_up(repeat), volume_down(repeat), mute, play_pause, next_track, prev_track, "
         "brightness_up(repeat), brightness_down(repeat), "
         "scroll_down(repeat), scroll_up(repeat), swipe_left(repeat), swipe_right(repeat), "
         "type_text(text:英文/数字,enter:true/false), press_key(key,mod), "
         "mouse_move(dx,dy), mouse_click(button:left|right|double), tap(x,y), swipe(x1,y1,x2,y2,ms), "
         "switch_target(target:iphone|android|auto)。";
    return p;
}

PhoneTarget PhoneController::resolveTarget(const std::string &requested) const {
    const std::string r = toLowerCopy(requested);
    if (r == "iphone" || r == "ios" || r == "ble") return PhoneTarget::IPHONE;
    if (r == "android" || r == "adb") return PhoneTarget::ANDROID;

    if (target_ == PhoneTarget::IPHONE) return PhoneTarget::IPHONE;
    if (target_ == PhoneTarget::ANDROID) return PhoneTarget::ANDROID;

    // AUTO: prefer live connected iPhone BLE, otherwise configured Android ADB
    if (bleEnabled_ && ble_.isConnected()) {
        return PhoneTarget::IPHONE;
    }
    if (isAndroidConfigured()) {
        return PhoneTarget::ANDROID;
    }
    return bleEnabled_ ? PhoneTarget::IPHONE : PhoneTarget::ANDROID;
}

bool PhoneController::extractAndExecute(std::string &ioReply, bool &outAllSucceeded, std::string &outErr) {
    outAllSucceeded = true;
    outErr.clear();

    static constexpr const char *kOpenTag  = "<<PHONE:";
    static constexpr const char *kCloseTag = ">>";
    const size_t openLen = strlen(kOpenTag);
    const size_t closeLen = strlen(kCloseTag);

    std::vector<std::string> actions;
    std::string cleaned;
    cleaned.reserve(ioReply.size());

    size_t pos = 0;
    while (pos < ioReply.size()) {
        const size_t openPos = ioReply.find(kOpenTag, pos);
        if (openPos == std::string::npos) {
            cleaned.append(ioReply, pos, ioReply.size() - pos);
            break;
        }
        cleaned.append(ioReply, pos, openPos - pos);
        const size_t closePos = ioReply.find(kCloseTag, openPos + openLen);
        if (closePos == std::string::npos) {
            // Malformed unclosed tag: strip trailing junk cleanly
            break;
        }
        actions.push_back(trimCopy(ioReply.substr(openPos + openLen, closePos - (openPos + openLen))));
        pos = closePos + closeLen;
    }

    if (actions.empty()) {
        return false;
    }

    ioReply = trimCopy(cleaned);
    if (!enabled_) {
        outAllSucceeded = false;
        outErr = "手机控制功能未开启";
        return true;
    }

    for (size_t i = 0; i < actions.size(); ++i) {
        std::string err;
        Serial.printf("[PhoneCtrl] Executing action #%u: %s\n",
                      static_cast<unsigned>(i + 1), actions[i].c_str());
        if (!executeJsonAction(actions[i], err)) {
            outAllSucceeded = false;
            if (outErr.empty()) {
                outErr = err;
            }
            Serial.printf("[PhoneCtrl] Action failed: %s\n", err.c_str());
        }
        if (i + 1 < actions.size()) {
            vTaskDelay(pdMS_TO_TICKS(180));
        }
    }
    return true;
}

bool PhoneController::executeJsonAction(const std::string &jsonStrIn, std::string &outErr) {
    cJSON *root = cJSON_Parse(jsonStrIn.c_str());
    if (root == nullptr) {
        outErr = "手机控制指令解析失败";
        return false;
    }

    const std::string action = toLowerCopy(jsonStr(root, "action"));
    const std::string reqTarget = jsonStr(root, "target", "auto");

    if (action == "switch_target") {
        const std::string t = toLowerCopy(reqTarget);
        if (t == "iphone" || t == "ios" || t == "ble") {
            target_ = PhoneTarget::IPHONE;
        } else if (t == "android" || t == "adb") {
            target_ = PhoneTarget::ANDROID;
        } else {
            target_ = PhoneTarget::AUTO;
        }
        cJSON_Delete(root);
        Serial.printf("[PhoneCtrl] Switched target -> %s\n", t.c_str());
        return true;
    }

    const PhoneTarget resolved = resolveTarget(reqTarget);
    bool ok = false;
    if (resolved == PhoneTarget::IPHONE) {
        ok = executeIphoneAction(action, root, outErr);
    } else {
        ok = executeAndroidAction(action, root, outErr);
    }
    cJSON_Delete(root);
    return ok;
}

bool PhoneController::executeIphoneAction(const std::string &action, const void *cjsonObj, std::string &outErr) {
    if (!bleEnabled_ || !ble_.isInitialized()) {
        outErr = "蓝牙键鼠功能未开启";
        return false;
    }
    if (!ble_.isConnected()) {
        outErr = "蓝牙尚未连接苹果手机，请在手机蓝牙中配对小智";
        return false;
    }

    const cJSON *obj = static_cast<const cJSON *>(cjsonObj);
    int repeat = jsonInt(obj, "repeat", 1);
    if (repeat < 1) repeat = 1;
    if (repeat > 10) repeat = 10;

    if (action == "volume_up")       return ble_.volumeUp(repeat);
    if (action == "volume_down")     return ble_.volumeDown(repeat);
    if (action == "mute")            return ble_.mute();
    if (action == "play_pause")      return ble_.playPause();
    if (action == "next_track")      return ble_.nextTrack();
    if (action == "prev_track")      return ble_.prevTrack();
    if (action == "brightness_up")   return ble_.brightnessUp(repeat);
    if (action == "brightness_down") return ble_.brightnessDown(repeat);
    if (action == "home")            return ble_.goHome();
    if (action == "back")            return ble_.goBack();
    if (action == "app_switcher")    return ble_.openAppSwitcher();
    if (action == "spotlight")       return ble_.openSpotlight();
    if (action == "lock")            return ble_.lockScreen();
    if (action == "wake")            return ble_.wakeScreen();
    if (action == "screenshot")      return ble_.takeScreenshot();

    if (action == "open_app") {
        const std::string app = jsonStr(obj, "app");
        if (!ble_.openApp(app)) {
            outErr = "无法在苹果手机搜索该应用名称";
            return false;
        }
        return true;
    }
    if (action == "open_url") {
        return ble_.openUrl(jsonStr(obj, "url"));
    }
    if (action == "type_text") {
        return ble_.typeText(jsonStr(obj, "text"), jsonBool(obj, "enter", false));
    }
    if (action == "press_key") {
        const std::string key = jsonStr(obj, "key");
        const uint8_t mod = parseModifiers(jsonStr(obj, "mod"));
        if (!ble_.pressNamedKey(key, mod)) {
            outErr = "不支持的键盘按键";
            return false;
        }
        return true;
    }
    if (action == "scroll_down") {
        const int amount = jsonInt(obj, "amount", 8) * repeat;
        return ble_.mouseScroll(-amount);
    }
    if (action == "scroll_up") {
        const int amount = jsonInt(obj, "amount", 8) * repeat;
        return ble_.mouseScroll(amount);
    }
    if (action == "swipe_left") {
        for (int i = 0; i < repeat; ++i) {
            ble_.mouseDrag(-160, 0);
            if (i + 1 < repeat) vTaskDelay(pdMS_TO_TICKS(160));
        }
        return true;
    }
    if (action == "swipe_right") {
        for (int i = 0; i < repeat; ++i) {
            ble_.mouseDrag(160, 0);
            if (i + 1 < repeat) vTaskDelay(pdMS_TO_TICKS(160));
        }
        return true;
    }
    if (action == "mouse_move") {
        return ble_.mouseMove(jsonInt(obj, "dx", 0), jsonInt(obj, "dy", 0));
    }
    if (action == "mouse_click" || action == "tap") {
        const std::string btn = toLowerCopy(jsonStr(obj, "button", "left"));
        return ble_.mouseClick(btn == "right", btn == "double");
    }
    if (action == "swipe") {
        const int dx = jsonInt(obj, "x2", 0) - jsonInt(obj, "x1", 0);
        const int dy = jsonInt(obj, "y2", 0) - jsonInt(obj, "y1", 0);
        return ble_.mouseDrag(dx / 3, dy / 3);
    }

    outErr = "苹果蓝牙暂不支持该操作";
    return false;
}

bool PhoneController::executeAndroidAction(const std::string &action, const void *cjsonObj, std::string &outErr) {
    if (!adbEnabled_) {
        outErr = "安卓无线调试控制未开启";
        return false;
    }
    if (!adb_.isConfigured()) {
        outErr = "请先在配置文件中填写安卓手机地址";
        return false;
    }

    const cJSON *obj = static_cast<const cJSON *>(cjsonObj);
    int repeat = jsonInt(obj, "repeat", 1);
    if (repeat < 1) repeat = 1;
    if (repeat > 10) repeat = 10;

    if (action == "volume_up")       return adb_.keyEvent(24, repeat, outErr);
    if (action == "volume_down")     return adb_.keyEvent(25, repeat, outErr);
    if (action == "mute")            return adb_.keyEvent(164, 1, outErr);
    if (action == "play_pause")      return adb_.keyEvent(85, 1, outErr);
    if (action == "next_track")      return adb_.keyEvent(87, 1, outErr);
    if (action == "prev_track")      return adb_.keyEvent(88, 1, outErr);
    if (action == "brightness_up")   return adb_.keyEvent(221, repeat, outErr);
    if (action == "brightness_down") return adb_.keyEvent(220, repeat, outErr);
    if (action == "home")            return adb_.keyEvent(3, 1, outErr);
    if (action == "back")            return adb_.keyEvent(4, 1, outErr);
    if (action == "app_switcher")    return adb_.keyEvent(187, 1, outErr);
    if (action == "lock")            return adb_.keyEvent(223, 1, outErr);
    if (action == "wake")            return adb_.keyEvent(224, 1, outErr);
    if (action == "screenshot")      return adb_.keyEvent(120, 1, outErr);

    if (action == "open_app") {
        return adb_.openApp(jsonStr(obj, "app"), outErr);
    }
    if (action == "open_url") {
        return adb_.openUrl(jsonStr(obj, "url"), outErr);
    }
    if (action == "type_text") {
        return adb_.typeText(jsonStr(obj, "text"), jsonBool(obj, "enter", false), outErr);
    }
    if (action == "press_key") {
        const int kc = namedKeyToAndroidKeycode(jsonStr(obj, "key"));
        if (kc == 0) {
            outErr = "不支持的安卓按键";
            return false;
        }
        return adb_.keyEvent(kc, repeat, outErr);
    }
    if (action == "scroll_down") {
        for (int i = 0; i < repeat; ++i) {
            if (!adb_.swipe(540, 1550, 540, 550, 260, outErr)) return false;
            if (i + 1 < repeat) vTaskDelay(pdMS_TO_TICKS(180));
        }
        return true;
    }
    if (action == "scroll_up") {
        for (int i = 0; i < repeat; ++i) {
            if (!adb_.swipe(540, 550, 540, 1550, 260, outErr)) return false;
            if (i + 1 < repeat) vTaskDelay(pdMS_TO_TICKS(180));
        }
        return true;
    }
    if (action == "swipe_left") {
        for (int i = 0; i < repeat; ++i) {
            if (!adb_.swipe(900, 1100, 180, 1100, 220, outErr)) return false;
            if (i + 1 < repeat) vTaskDelay(pdMS_TO_TICKS(180));
        }
        return true;
    }
    if (action == "swipe_right") {
        for (int i = 0; i < repeat; ++i) {
            if (!adb_.swipe(180, 1100, 900, 1100, 220, outErr)) return false;
            if (i + 1 < repeat) vTaskDelay(pdMS_TO_TICKS(180));
        }
        return true;
    }
    if (action == "tap" || action == "mouse_click") {
        return adb_.tap(jsonInt(obj, "x", 540), jsonInt(obj, "y", 1100), outErr);
    }
    if (action == "swipe") {
        return adb_.swipe(jsonInt(obj, "x1", 540), jsonInt(obj, "y1", 1400),
                          jsonInt(obj, "x2", 540), jsonInt(obj, "y2", 600),
                          jsonInt(obj, "ms", 280), outErr);
    }
    if (action == "adb_shell") {
        const std::string cmd = jsonStr(obj, "cmd");
        if (!isSafeShellCmd(cmd)) {
            outErr = "出于安全考虑已拦截该系统命令";
            return false;
        }
        std::string out;
        return adb_.runShell(cmd, out, outErr);
    }

    outErr = "安卓调试暂不支持该操作";
    return false;
}
