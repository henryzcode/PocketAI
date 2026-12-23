#pragma once

#include <WiFiClient.h>
#ifndef MBEDTLS_ALLOW_PRIVATE_ACCESS
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#endif
#ifndef MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#endif
#if __has_include(<mbedtls/private/rsa.h>)
#include <mbedtls/private/rsa.h>
#else
#include <mbedtls/rsa.h>
#endif
#include <stdint.h>
#include <string>

class AdbClient {
  public:
    AdbClient();
    ~AdbClient();

    void configure(const std::string &host, uint16_t port, uint32_t timeoutMs);
    bool preloadKey() { return ensureRsaKey(); }
    bool isConfigured() const { return !host_.empty() && port_ > 0; }
    bool isConnected() { return connected_ && sock_.connected(); }
    const std::string &host() const { return host_; }
    uint16_t port() const { return port_; }

    bool connect(std::string &outErr);
    void disconnect();
    bool runShell(const std::string &cmd, std::string &outOutput, std::string &outErr);

    // High-level Android actions over ADB shell
    bool openApp(const std::string &appName, std::string &outErr);
    bool openUrl(const std::string &url, std::string &outErr);
    bool tap(int x, int y, std::string &outErr);
    bool swipe(int x1, int y1, int x2, int y2, int durationMs, std::string &outErr);
    bool typeText(const std::string &text, bool pressEnter, std::string &outErr);
    bool keyEvent(int keycode, int repeat, std::string &outErr);

  private:
    struct __attribute__((packed)) AdbMessage {
        uint32_t command;
        uint32_t arg0;
        uint32_t arg1;
        uint32_t data_length;
        uint32_t data_check;
        uint32_t magic;
    };

    bool ensureRsaKey();
    bool buildAndroidPublicKeyString(std::string &outPubKey);
    bool signToken(const uint8_t *token, size_t tokenLen, uint8_t sigOut[256]);

    bool sendMessage(uint32_t cmd, uint32_t arg0, uint32_t arg1, const void *data, size_t len);
    bool readMessage(AdbMessage &hdr, std::string &payload, uint32_t timeoutMs);
    bool readExact(uint8_t *dst, size_t len, uint32_t timeoutMs);
    static uint32_t checksum(const uint8_t *data, size_t len);
    static std::string escapeForInputText(const std::string &in);
    static std::string resolveAndroidPackage(const std::string &appName, std::string &outSpecialCmd);

    std::string host_;
    uint16_t port_ = 5555;
    uint32_t timeoutMs_ = 4000;
    WiFiClient sock_;
    bool connected_ = false;
    uint32_t nextLocalId_ = 1;

    mbedtls_rsa_context rsa_;
    bool rsaReady_ = false;
};
