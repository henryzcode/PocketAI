#pragma once

#include "adb_client.h"
#include "app_settings.h"
#include "ble_hid_controller.h"
#include <string>

enum class PhoneTarget : uint8_t {
    AUTO,
    IPHONE,
    ANDROID,
};

class PhoneController {
  public:
    bool begin(const AppSettings &settings);
    bool isEnabled() const { return enabled_; }

    bool isIphoneConnected() const { return ble_.isConnected(); }
    bool isAndroidConfigured() const { return adbEnabled_ && adb_.isConfigured(); }
    PhoneTarget activeTarget() const { return target_; }
    void setTarget(PhoneTarget target) { target_ = target; }

    // Concise system-prompt instructions appended when phone control is enabled
    std::string buildPromptAppendix() const;

    // Strips all <<PHONE:{...}>> tags from ioReply and executes each action in order.
    // Returns true if any phone action tag was found and processed.
    bool extractAndExecute(std::string &ioReply, bool &outAllSucceeded, std::string &outErr);

  private:
    bool executeJsonAction(const std::string &jsonStr, std::string &outErr);
    PhoneTarget resolveTarget(const std::string &requested) const;
    bool executeIphoneAction(const std::string &action, const void *cjsonObj, std::string &outErr);
    bool executeAndroidAction(const std::string &action, const void *cjsonObj, std::string &outErr);

    BleHidController ble_;
    AdbClient adb_;

    bool enabled_ = false;
    bool bleEnabled_ = false;
    bool adbEnabled_ = false;
    PhoneTarget target_ = PhoneTarget::AUTO;
};
