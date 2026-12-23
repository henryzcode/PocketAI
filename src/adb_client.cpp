#include "adb_client.h"
#include <Arduino.h>
#include <Preferences.h>
#include <esp_random.h>
#include <mbedtls/base64.h>
#if __has_include(<mbedtls/private/bignum.h>)
#include <mbedtls/private/bignum.h>
#else
#include <mbedtls/bignum.h>
#endif
#include <cctype>
#include <cstdio>
#include <cstring>

namespace {

constexpr uint32_t A_CNXN = 0x4e584e43;
constexpr uint32_t A_AUTH = 0x48545541;
constexpr uint32_t A_OPEN = 0x4e45504f;
constexpr uint32_t A_OKAY = 0x59414b4f;
constexpr uint32_t A_CLSE = 0x45534c43;
constexpr uint32_t A_WRTE = 0x45545257;

constexpr uint32_t ADB_VERSION = 0x01000000;
constexpr uint32_t ADB_MAXDATA = 4096;

constexpr uint32_t ADB_AUTH_TOKEN        = 1;
constexpr uint32_t ADB_AUTH_SIGNATURE    = 2;
constexpr uint32_t ADB_AUTH_RSAPUBLICKEY = 3;

constexpr size_t RSA_MOD_BYTES   = 256;
constexpr size_t RSA_PRIME_BYTES = 128;
// N(256) + P(128) + Q(128) + D(256) + DP(128) + DQ(128) + QP(128) = 1152 bytes
constexpr size_t RSA_BLOB_BYTES  = 256 + 128 + 128 + 256 + 128 + 128 + 128;

int espRngCallback(void *, unsigned char *buf, size_t len) {
    esp_fill_random(buf, len);
    return 0;
}

void writeBeToLe(const uint8_t *be, uint8_t *le, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        le[i] = be[len - 1 - i];
    }
}

std::string toLowerCopy(const std::string &in) {
    std::string out = in;
    for (char &c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

}  // namespace

AdbClient::AdbClient() {
    mbedtls_rsa_init(&rsa_);
}

AdbClient::~AdbClient() {
    disconnect();
    mbedtls_rsa_free(&rsa_);
}

void AdbClient::configure(const std::string &host, uint16_t port, uint32_t timeoutMs) {
    if (host_ != host || port_ != port) {
        disconnect();
    }
    host_ = host;
    port_ = port > 0 ? port : 5555;
    timeoutMs_ = (timeoutMs >= 1000) ? timeoutMs : 4000;
}

uint32_t AdbClient::checksum(const uint8_t *data, size_t len) {
    uint32_t sum = 0;
    for (size_t i = 0; i < len; ++i) {
        sum += data[i];
    }
    return sum;
}

bool AdbClient::ensureRsaKey() {
    if (rsaReady_) {
        return true;
    }

    Preferences prefs;
    if (prefs.begin("pocketai_adb", false)) {
        const size_t storedLen = prefs.getBytesLength("rsa2048");
        if (storedLen == RSA_BLOB_BYTES) {
            uint8_t blob[RSA_BLOB_BYTES];
            if (prefs.getBytes("rsa2048", blob, RSA_BLOB_BYTES) == RSA_BLOB_BYTES) {
                mbedtls_rsa_free(&rsa_);
                mbedtls_rsa_init(&rsa_);
                rsa_.len = RSA_MOD_BYTES;
                mbedtls_mpi_read_binary(&rsa_.N, blob + 0, RSA_MOD_BYTES);
                mbedtls_mpi_read_binary(&rsa_.P, blob + 256, RSA_PRIME_BYTES);
                mbedtls_mpi_read_binary(&rsa_.Q, blob + 384, RSA_PRIME_BYTES);
                mbedtls_mpi_read_binary(&rsa_.D, blob + 512, RSA_MOD_BYTES);
                mbedtls_mpi_read_binary(&rsa_.DP, blob + 768, RSA_PRIME_BYTES);
                mbedtls_mpi_read_binary(&rsa_.DQ, blob + 896, RSA_PRIME_BYTES);
                mbedtls_mpi_read_binary(&rsa_.QP, blob + 1024, RSA_PRIME_BYTES);
                mbedtls_mpi_lset(&rsa_.E, 65537);

                if (mbedtls_rsa_check_privkey(&rsa_) == 0) {
                    rsaReady_ = true;
                    Serial.println("[ADB] Loaded persistent RSA-2048 key from NVS");
                }
            }
        }
        prefs.end();
    }

    if (rsaReady_) {
        return true;
    }

    Serial.println("[ADB] Generating persistent RSA-2048 key (one-time)...");
    const uint32_t t0 = millis();
    mbedtls_rsa_free(&rsa_);
    mbedtls_rsa_init(&rsa_);
    int rc = mbedtls_rsa_gen_key(&rsa_, espRngCallback, nullptr, 2048, 65537);
    if (rc != 0) {
        Serial.printf("[ADB] mbedtls_rsa_gen_key failed: -0x%x\n", -rc);
        return false;
    }

    uint8_t blob[RSA_BLOB_BYTES];
    mbedtls_mpi_write_binary(&rsa_.N, blob + 0, RSA_MOD_BYTES);
    mbedtls_mpi_write_binary(&rsa_.P, blob + 256, RSA_PRIME_BYTES);
    mbedtls_mpi_write_binary(&rsa_.Q, blob + 384, RSA_PRIME_BYTES);
    mbedtls_mpi_write_binary(&rsa_.D, blob + 512, RSA_MOD_BYTES);
    mbedtls_mpi_write_binary(&rsa_.DP, blob + 768, RSA_PRIME_BYTES);
    mbedtls_mpi_write_binary(&rsa_.DQ, blob + 896, RSA_PRIME_BYTES);
    mbedtls_mpi_write_binary(&rsa_.QP, blob + 1024, RSA_PRIME_BYTES);
    if (prefs.begin("pocketai_adb", false)) {
        prefs.putBytes("rsa2048", blob, RSA_BLOB_BYTES);
        prefs.end();
    }

    rsaReady_ = true;
    Serial.printf("[ADB] RSA-2048 key generated & saved (%lu ms)\n",
                  static_cast<unsigned long>(millis() - t0));
    return true;
}

bool AdbClient::buildAndroidPublicKeyString(std::string &outPubKey) {
    if (!ensureRsaKey()) {
        return false;
    }

    struct __attribute__((packed)) AndroidRsaPubKey {
        uint32_t modulus_size_words;
        uint32_t n0inv;
        uint8_t modulus[256];
        uint8_t rr[256];
        uint32_t exponent;
    };

    mbedtls_mpi r, rr;
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&rr);

    uint8_t nBe[256] = {0};
    uint8_t rrBe[256] = {0};
    mbedtls_mpi_write_binary(&rsa_.N, nBe, 256);

    // rr = (2^2048)^2 mod N = 2^4096 mod N
    mbedtls_mpi_lset(&r, 1);
    mbedtls_mpi_shift_l(&r, 4096);
    mbedtls_mpi_mod_mpi(&rr, &r, &rsa_.N);
    mbedtls_mpi_write_binary(&rr, rrBe, 256);

    AndroidRsaPubKey pub = {};
    pub.modulus_size_words = 64;
    writeBeToLe(nBe, pub.modulus, 256);
    writeBeToLe(rrBe, pub.rr, 256);
    pub.exponent = 65537;

    // n0inv = -1 / N[0] mod 2^32 via Newton-Raphson
    const uint32_t n0 = static_cast<uint32_t>(pub.modulus[0]) |
                        (static_cast<uint32_t>(pub.modulus[1]) << 8) |
                        (static_cast<uint32_t>(pub.modulus[2]) << 16) |
                        (static_cast<uint32_t>(pub.modulus[3]) << 24);
    uint32_t inv = 1;
    for (int i = 0; i < 5; ++i) {
        inv *= (2U - n0 * inv);
    }
    pub.n0inv = 0U - inv;

    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&rr);

    unsigned char b64[800];
    size_t b64Len = 0;
    if (mbedtls_base64_encode(b64, sizeof(b64), &b64Len,
                              reinterpret_cast<const uint8_t *>(&pub), sizeof(pub)) != 0) {
        return false;
    }
    outPubKey.assign(reinterpret_cast<char *>(b64), b64Len);
    outPubKey += " pocketai@esp32";
    outPubKey.push_back('\0');
    return true;
}

bool AdbClient::signToken(const uint8_t *token, size_t tokenLen, uint8_t sigOut[256]) {
    if (!ensureRsaKey() || token == nullptr || tokenLen == 0) {
        return false;
    }
    const int rc = mbedtls_rsa_pkcs1_sign(
        &rsa_, espRngCallback, nullptr, MBEDTLS_MD_SHA1,
        static_cast<unsigned int>(tokenLen), token, sigOut);
    if (rc != 0) {
        Serial.printf("[ADB] mbedtls_rsa_pkcs1_sign failed: -0x%x\n", -rc);
        return false;
    }
    return true;
}

bool AdbClient::sendMessage(uint32_t cmd, uint32_t arg0, uint32_t arg1, const void *data, size_t len) {
    if (!sock_.connected()) {
        return false;
    }
    AdbMessage hdr = {};
    hdr.command = cmd;
    hdr.arg0 = arg0;
    hdr.arg1 = arg1;
    hdr.data_length = static_cast<uint32_t>(len);
    hdr.data_check = (data && len > 0) ? checksum(static_cast<const uint8_t *>(data), len) : 0;
    hdr.magic = cmd ^ 0xFFFFFFFFU;

    if (sock_.write(reinterpret_cast<const uint8_t *>(&hdr), sizeof(hdr)) != sizeof(hdr)) {
        return false;
    }
    if (data && len > 0) {
        if (sock_.write(static_cast<const uint8_t *>(data), len) != len) {
            return false;
        }
    }
    sock_.flush();
    return true;
}

bool AdbClient::readExact(uint8_t *dst, size_t len, uint32_t timeoutMs) {
    const uint32_t deadline = millis() + timeoutMs;
    size_t got = 0;
    while (got < len && static_cast<int32_t>(millis() - deadline) < 0) {
        const int avail = sock_.available();
        if (avail > 0) {
            const size_t want = len - got;
            const size_t take = (static_cast<size_t>(avail) < want) ? static_cast<size_t>(avail) : want;
            const int n = sock_.read(dst + got, take);
            if (n > 0) {
                got += static_cast<size_t>(n);
                continue;
            }
        }
        if (!sock_.connected()) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return got == len;
}

bool AdbClient::readMessage(AdbMessage &hdr, std::string &payload, uint32_t timeoutMs) {
    if (!readExact(reinterpret_cast<uint8_t *>(&hdr), sizeof(hdr), timeoutMs)) {
        return false;
    }
    if (hdr.magic != (hdr.command ^ 0xFFFFFFFFU)) {
        Serial.printf("[ADB] Invalid magic: cmd=0x%08lx magic=0x%08lx\n",
                      static_cast<unsigned long>(hdr.command),
                      static_cast<unsigned long>(hdr.magic));
        return false;
    }
    payload.clear();
    if (hdr.data_length > 0) {
        if (hdr.data_length > 65536) {
            return false;
        }
        payload.resize(hdr.data_length);
        if (!readExact(reinterpret_cast<uint8_t *>(&payload[0]), hdr.data_length, timeoutMs)) {
            return false;
        }
    }
    return true;
}

void AdbClient::disconnect() {
    if (sock_.connected()) {
        sock_.stop();
    }
    connected_ = false;
}

bool AdbClient::connect(std::string &outErr) {
    if (!isConfigured()) {
        outErr = "未在配置文件中填写安卓手机地址";
        return false;
    }
    if (connected_ && sock_.connected()) {
        return true;
    }

    disconnect();
    if (!ensureRsaKey()) {
        outErr = "安卓调试密钥生成失败";
        return false;
    }

    Serial.printf("[ADB] Connecting %s:%u ...\n", host_.c_str(), port_);
    if (!sock_.connect(host_.c_str(), port_, static_cast<int32_t>(timeoutMs_))) {
        outErr = "无法连接安卓无线调试，请确认已开启五五五五端口";
        return false;
    }
    sock_.setNoDelay(true);

    static constexpr char kBanner[] = "host::";
    if (!sendMessage(A_CNXN, ADB_VERSION, ADB_MAXDATA, kBanner, sizeof(kBanner))) {
        disconnect();
        outErr = "安卓调试握手发送失败";
        return false;
    }

    bool sentSignature = false;
    bool sentPubKey = false;
    for (int step = 0; step < 4; ++step) {
        AdbMessage hdr = {};
        std::string payload;
        const uint32_t waitMs = sentPubKey ? 18000 : timeoutMs_;
        if (!readMessage(hdr, payload, waitMs)) {
            disconnect();
            outErr = sentPubKey ? "请在安卓手机上点击允许无线调试授权" : "安卓调试连接超时";
            return false;
        }

        if (hdr.command == A_CNXN) {
            connected_ = true;
            Serial.printf("[ADB] Connected & authenticated: %s\n", payload.c_str());
            return true;
        }

        if (hdr.command == A_AUTH && hdr.arg0 == ADB_AUTH_TOKEN) {
            if (!sentSignature) {
                uint8_t sig[256] = {0};
                if (!signToken(reinterpret_cast<const uint8_t *>(payload.data()), payload.size(), sig) ||
                    !sendMessage(A_AUTH, ADB_AUTH_SIGNATURE, 0, sig, sizeof(sig))) {
                    disconnect();
                    outErr = "安卓调试签名失败";
                    return false;
                }
                sentSignature = true;
            } else if (!sentPubKey) {
                std::string pubKey;
                if (!buildAndroidPublicKeyString(pubKey) ||
                    !sendMessage(A_AUTH, ADB_AUTH_RSAPUBLICKEY, 0, pubKey.data(), pubKey.size())) {
                    disconnect();
                    outErr = "安卓调试公钥发送失败";
                    return false;
                }
                sentPubKey = true;
                Serial.println("[ADB] Sent RSA public key — tap 'Always allow' on Android screen");
            } else {
                disconnect();
                outErr = "安卓手机拒绝了无线调试授权";
                return false;
            }
        }
    }

    disconnect();
    outErr = "安卓调试认证失败";
    return false;
}

bool AdbClient::runShell(const std::string &cmd, std::string &outOutput, std::string &outErr) {
    outOutput.clear();
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!connect(outErr)) {
            return false;
        }

        const uint32_t localId = nextLocalId_++;
        if (nextLocalId_ == 0) nextLocalId_ = 1;

        std::string dest = "shell:" + cmd;
        dest.push_back('\0');
        if (!sendMessage(A_OPEN, localId, 0, dest.data(), dest.size())) {
            disconnect();
            if (attempt == 0) continue;
            outErr = "安卓命令发送失败";
            return false;
        }

        uint32_t remoteId = 0;
        const uint32_t deadline = millis() + timeoutMs_;
        bool opened = false;
        bool broken = false;

        while (static_cast<int32_t>(millis() - deadline) < 0) {
            AdbMessage hdr = {};
            std::string payload;
            if (!readMessage(hdr, payload, timeoutMs_)) {
                broken = true;
                break;
            }
            if (hdr.command == A_OKAY && hdr.arg1 == localId) {
                remoteId = hdr.arg0;
                opened = true;
            } else if (hdr.command == A_WRTE && hdr.arg1 == localId) {
                if (remoteId == 0) remoteId = hdr.arg0;
                if (outOutput.size() < 1024) {
                    outOutput.append(payload, 0, 1024 - outOutput.size());
                }
                sendMessage(A_OKAY, localId, remoteId, nullptr, 0);
            } else if (hdr.command == A_CLSE && hdr.arg1 == localId) {
                if (remoteId == 0) remoteId = hdr.arg0;
                sendMessage(A_CLSE, localId, remoteId, nullptr, 0);
                Serial.printf("[ADB] shell ok: %s\n", cmd.c_str());
                return true;
            }
        }

        if (broken) {
            disconnect();
            if (attempt == 0 && !opened) {
                continue;
            }
            outErr = "安卓无线调试连接中断";
            return false;
        }
        return opened;
    }
    return false;
}

std::string AdbClient::escapeForInputText(const std::string &in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (char c : in) {
        if (c == ' ') {
            out += "%s";
        } else if (c == '&' || c == '|' || c == ';' || c == '(' || c == ')' || c == '<' ||
                   c == '>' || c == '"' || c == '\'' || c == '\\' || c == '$' || c == '`') {
            out.push_back('\\');
            out.push_back(c);
        } else if (static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) <= 0x7E) {
            out.push_back(c);
        }
    }
    return out;
}

std::string AdbClient::resolveAndroidPackage(const std::string &appName, std::string &outSpecialCmd) {
    outSpecialCmd.clear();
    const std::string lower = toLowerCopy(appName);

    if (lower == "camera" || appName == "相机") {
        outSpecialCmd = "am start -a android.media.action.STILL_IMAGE_CAMERA";
        return "";
    }
    if (lower == "phone" || lower == "dialer" || appName == "电话") {
        outSpecialCmd = "am start -a android.intent.action.DIAL";
        return "";
    }
    if (lower == "clock" || lower == "alarm" || appName == "时钟" || appName == "闹钟") {
        outSpecialCmd = "am start -a android.intent.action.SHOW_ALARMS";
        return "";
    }
    if (lower == "settings" || appName == "设置") {
        outSpecialCmd = "am start -a android.settings.SETTINGS";
        return "";
    }

    struct PkgMap {
        const char *alias;
        const char *pkg;
    };
    static constexpr PkgMap kPkgs[] = {
        {"微信", "com.tencent.mm"},
        {"wechat", "com.tencent.mm"},
        {"支付宝", "com.eg.android.AlipayGphone"},
        {"alipay", "com.eg.android.AlipayGphone"},
        {"抖音", "com.ss.android.ugc.aweme"},
        {"douyin", "com.ss.android.ugc.aweme"},
        {"tiktok", "com.zhiliaoapp.musically"},
        {"哔哩哔哩", "tv.danmaku.bili"},
        {"b站", "tv.danmaku.bili"},
        {"bilibili", "tv.danmaku.bili"},
        {"小红书", "com.xingin.xhs"},
        {"xiaohongshu", "com.xingin.xhs"},
        {"淘宝", "com.taobao.taobao"},
        {"taobao", "com.taobao.taobao"},
        {"京东", "com.jingdong.app.mall"},
        {"美团", "com.sankuai.meituan"},
        {"meituan", "com.sankuai.meituan"},
        {"高德地图", "com.autonavi.minimap"},
        {"高德", "com.autonavi.minimap"},
        {"amap", "com.autonavi.minimap"},
        {"百度地图", "com.baidu.BaiduMap"},
        {"qq", "com.tencent.mobileqq"},
        {"网易云音乐", "com.netease.cloudmusic"},
        {"netease", "com.netease.cloudmusic"},
        {"qq音乐", "com.tencent.qqmusic"},
        {"spotify", "com.spotify.music"},
        {"youtube", "com.google.android.youtube"},
        {"chrome", "com.android.chrome"},
        {"浏览器", "com.android.chrome"},
        {"whatsapp", "com.whatsapp"},
        {"telegram", "org.telegram.messenger"},
        {"maps", "com.google.android.apps.maps"},
    };

    for (const auto &e : kPkgs) {
        if (lower == e.alias || appName == e.alias) {
            return e.pkg;
        }
    }

    // If caller passed a raw package name like "com.foo.bar"
    if (appName.find('.') != std::string::npos && appName.find(' ') == std::string::npos) {
        return appName;
    }
    return "";
}

bool AdbClient::openApp(const std::string &appName, std::string &outErr) {
    std::string specialCmd;
    const std::string pkg = resolveAndroidPackage(appName, specialCmd);
    std::string out;
    if (!specialCmd.empty()) {
        return runShell(specialCmd, out, outErr);
    }
    if (pkg.empty()) {
        outErr = "未找到对应的安卓应用包名";
        return false;
    }
    return runShell("monkey -p " + pkg + " -c android.intent.category.LAUNCHER 1", out, outErr);
}

bool AdbClient::openUrl(const std::string &url, std::string &outErr) {
    if (url.empty()) {
        outErr = "网址为空";
        return false;
    }
    std::string safe;
    for (char c : url) {
        if (c != '\'' && c != '"' && c != ';' && c != '&' && c != '|' && c != '`' && c != '$') {
            safe.push_back(c);
        }
    }
    std::string out;
    return runShell("am start -a android.intent.action.VIEW -d '" + safe + "'", out, outErr);
}

bool AdbClient::tap(int x, int y, std::string &outErr) {
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "input tap %d %d", x, y);
    std::string out;
    return runShell(cmd, out, outErr);
}

bool AdbClient::swipe(int x1, int y1, int x2, int y2, int durationMs, std::string &outErr) {
    if (durationMs < 50) durationMs = 50;
    if (durationMs > 2000) durationMs = 2000;
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "input swipe %d %d %d %d %d", x1, y1, x2, y2, durationMs);
    std::string out;
    return runShell(cmd, out, outErr);
}

bool AdbClient::typeText(const std::string &text, bool pressEnter, std::string &outErr) {
    const std::string esc = escapeForInputText(text);
    if (esc.empty()) {
        outErr = "安卓文本输入仅支持英文或数字字符";
        return false;
    }
    std::string cmd = "input text " + esc;
    if (pressEnter) {
        cmd += " && input keyevent 66";
    }
    std::string out;
    return runShell(cmd, out, outErr);
}

bool AdbClient::keyEvent(int keycode, int repeat, std::string &outErr) {
    if (repeat < 1) repeat = 1;
    if (repeat > 15) repeat = 15;
    std::string cmd;
    for (int i = 0; i < repeat; ++i) {
        if (i > 0) cmd += " && ";
        cmd += "input keyevent " + std::to_string(keycode);
    }
    std::string out;
    return runShell(cmd, out, outErr);
}
