#define POCKETAI_RAW_SECRETS_GEN
#include "runtime_secrets.h"
#include "secrets_gen.h"
#include <Arduino.h>
#include <Preferences.h>
#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <psa/crypto.h>
#include <string.h>
#include <vector>

namespace {

constexpr const char *kNvsNamespace = "pocket_env";
constexpr const char *kAadStr = "pocketlink-env-v1";
constexpr size_t kAadLen = 17;

struct SecretFieldDesc {
    const char *envKey;
    const char *nvsKey;  // <= 15 chars for ESP-IDF NVS
    std::string RuntimeSecrets::*member;
};

const SecretFieldDesc kFields[] = {
    {"WIFI_SSID", "w_ssid", &RuntimeSecrets::wifiSsid},
    {"WIFI_PASSWORD", "w_pass", &RuntimeSecrets::wifiPassword},
    {"STT_API_URL", "s_url", &RuntimeSecrets::sttApiUrl},
    {"STT_API_KEY", "s_key", &RuntimeSecrets::sttApiKey},
    {"STT_MODEL", "s_mod", &RuntimeSecrets::sttModel},
    {"LOCAL_STT_API_URL", "ls_url", &RuntimeSecrets::localSttApiUrl},
    {"LOCAL_STT_API_KEY", "ls_key", &RuntimeSecrets::localSttApiKey},
    {"LOCAL_STT_MODEL", "ls_mod", &RuntimeSecrets::localSttModel},
    {"LLM_API_URL", "l_url", &RuntimeSecrets::llmApiUrl},
    {"LLM_API_KEY", "l_key", &RuntimeSecrets::llmApiKey},
    {"LLM_MODEL", "l_mod", &RuntimeSecrets::llmModel},
    {"TTS_API_URL", "t_url", &RuntimeSecrets::ttsApiUrl},
    {"TTS_API_KEY", "t_key", &RuntimeSecrets::ttsApiKey},
    {"TTS_MODEL", "t_mod", &RuntimeSecrets::ttsModel},
    {"TTS_VOICE", "t_voi", &RuntimeSecrets::ttsVoice},
    {"VOLC_LLM_API_URL", "v_lurl", &RuntimeSecrets::volcLlmApiUrl},
    {"VOLC_LLM_API_KEY", "v_lkey", &RuntimeSecrets::volcLlmApiKey},
    {"VOLC_LLM_MODEL", "v_lmod", &RuntimeSecrets::volcLlmModel},
    {"VOLC_APP_ID", "v_aid", &RuntimeSecrets::volcAppId},
    {"VOLC_ACCESS_TOKEN", "v_tok", &RuntimeSecrets::volcAccessToken},
    {"VOLC_STT_API_URL", "v_surl", &RuntimeSecrets::volcSttApiUrl},
    {"VOLC_STT_APP_ID", "v_said", &RuntimeSecrets::volcSttAppId},
    {"VOLC_STT_ACCESS_TOKEN", "v_stok", &RuntimeSecrets::volcSttAccessToken},
    {"VOLC_STT_RESOURCE_ID", "v_srid", &RuntimeSecrets::volcSttResourceId},
    {"VOLC_TTS_API_URL", "v_turl", &RuntimeSecrets::volcTtsApiUrl},
    {"VOLC_TTS_APP_ID", "v_taid", &RuntimeSecrets::volcTtsAppId},
    {"VOLC_TTS_ACCESS_TOKEN", "v_ttok", &RuntimeSecrets::volcTtsAccessToken},
    {"VOLC_TTS_RESOURCE_ID", "v_trid", &RuntimeSecrets::volcTtsResourceId},
    {"VOLC_TTS_CLUSTER", "v_tclu", &RuntimeSecrets::volcTtsCluster},
    {"VOLC_TTS_VOICE", "v_tvoi", &RuntimeSecrets::volcTtsVoice},
    {"COMPANION_PIN", "c_pin", &RuntimeSecrets::companionPin},
};

std::string b64Encode(const uint8_t *data, size_t len) {
    static const char kTbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
        const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
        const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(v >> 18) & 0x3F]);
        out.push_back(kTbl[(v >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kTbl[(v >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? kTbl[v & 0x3F] : '=');
    }
    return out;
}

int b64Val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool b64Decode(const std::string &in, std::vector<uint8_t> &out) {
    out.clear();
    out.reserve((in.size() * 3) / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=' || c == '\r' || c == '\n' || c == ' ') continue;
        int v = b64Val(c);
        if (v < 0) return false;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFFu));
        }
    }
    return true;
}

// Lightweight hardware SHA-256 KDF (64 rounds -> <0.2 ms on ESP32-S3, zero heap)
bool deriveAes256Key(const std::string &pin, const std::string &macLower,
                     const uint8_t salt[16], uint8_t keyOut[32]) {
    if (psa_crypto_init() != PSA_SUCCESS) return false;

    std::string init;
    init.reserve(32 + pin.size() + macLower.size() + 16);
    init += "PocketLink-ENV-v1:";
    init += pin;
    init += ":";
    init += macLower;
    init += ":";
    init.append(reinterpret_cast<const char *>(salt), 16);

    size_t hashLen = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256,
                         reinterpret_cast<const uint8_t *>(init.data()), init.size(),
                         keyOut, 32, &hashLen) != PSA_SUCCESS ||
        hashLen != 32) {
        return false;
    }

    uint8_t roundBuf[48];
    for (int i = 0; i < 63; ++i) {
        memcpy(roundBuf, keyOut, 32);
        memcpy(roundBuf + 32, salt, 16);
        if (psa_hash_compute(PSA_ALG_SHA_256, roundBuf, sizeof(roundBuf),
                             keyOut, 32, &hashLen) != PSA_SUCCESS ||
            hashLen != 32) {
            memset(roundBuf, 0, sizeof(roundBuf));
            return false;
        }
    }
    memset(roundBuf, 0, sizeof(roundBuf));
    return true;
}

}  // namespace

RuntimeSecrets &RuntimeSecrets::instance() {
    static RuntimeSecrets s;
    return s;
}

void RuntimeSecrets::begin(const std::string &defaultPin) {
    // 1) Seed from compile-time .env (secrets_gen.h)
    wifiSsid = SECRET_WIFI_SSID;
    wifiPassword = SECRET_WIFI_PASSWORD;
    sttApiUrl = SECRET_STT_API_URL;
    sttApiKey = SECRET_STT_API_KEY;
    sttModel = SECRET_STT_MODEL;
    localSttApiUrl = SECRET_LOCAL_STT_API_URL;
    localSttApiKey = SECRET_LOCAL_STT_API_KEY;
    localSttModel = SECRET_LOCAL_STT_MODEL;
    llmApiUrl = SECRET_LLM_API_URL;
    llmApiKey = SECRET_LLM_API_KEY;
    llmModel = SECRET_LLM_MODEL;
    ttsApiUrl = SECRET_TTS_API_URL;
    ttsApiKey = SECRET_TTS_API_KEY;
    ttsModel = SECRET_TTS_MODEL;
    ttsVoice = SECRET_TTS_VOICE;
    volcLlmApiUrl = SECRET_VOLC_LLM_API_URL;
    volcLlmApiKey = SECRET_VOLC_LLM_API_KEY;
    volcLlmModel = SECRET_VOLC_LLM_MODEL;
    volcAppId = SECRET_VOLC_APP_ID;
    volcAccessToken = SECRET_VOLC_ACCESS_TOKEN;
    volcSttApiUrl = SECRET_VOLC_STT_API_URL;
    volcSttAppId = SECRET_VOLC_STT_APP_ID;
    volcSttAccessToken = SECRET_VOLC_STT_ACCESS_TOKEN;
    volcSttResourceId = SECRET_VOLC_STT_RESOURCE_ID;
    volcTtsApiUrl = SECRET_VOLC_TTS_API_URL;
    volcTtsAppId = SECRET_VOLC_TTS_APP_ID;
    volcTtsAccessToken = SECRET_VOLC_TTS_ACCESS_TOKEN;
    volcTtsResourceId = SECRET_VOLC_TTS_RESOURCE_ID;
    volcTtsCluster = SECRET_VOLC_TTS_CLUSTER;
    volcTtsVoice = SECRET_VOLC_TTS_VOICE;
    companionPin = SECRET_COMPANION_PIN;
    if (companionPin.empty()) {
        companionPin = defaultPin;
    }

    // 2) Overlay persisted NVS overrides pushed from Phone App
    Preferences prefs;
    int loadedCount = 0;
    if (prefs.begin(kNvsNamespace, true)) {
        for (const auto &f : kFields) {
            if (prefs.isKey(f.nvsKey)) {
                String val = prefs.getString(f.nvsKey, "");
                if (val.length() > 0) {
                    this->*(f.member) = val.c_str();
                    ++loadedCount;
                }
            }
        }
        prefs.end();
    }
    Serial.printf("[Secrets] Loaded runtime .env (%d NVS override(s))\n", loadedCount);
}

std::string RuntimeSecrets::activePin(const std::string &fallbackPin) const {
    if (!companionPin.empty()) return companionPin;
    return fallbackPin.empty() ? "884812" : fallbackPin;
}

std::string RuntimeSecrets::exportEnvJson() const {
    cJSON *root = cJSON_CreateObject();
    if (!root) return "{}";
    for (const auto &f : kFields) {
        if (strcmp(f.envKey, "COMPANION_PIN") == 0) continue;  // Never echo pairing PIN
        const std::string &val = this->*(f.member);
        if (!val.empty()) {
            cJSON_AddStringToObject(root, f.envKey, val.c_str());
        }
    }
    char *printed = cJSON_PrintUnformatted(root);
    std::string out = printed ? std::string(printed) : "{}";
    if (printed) free(printed);
    cJSON_Delete(root);
    return out;
}

int RuntimeSecrets::applyEnvJsonAndPersist(const char *json, size_t len, bool *outWifiChanged) {
    if (outWifiChanged) *outWifiChanged = false;
    if (!json || len == 0) return -1;

    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return -1;
    }

    Preferences prefs;
    const bool nvsOk = prefs.begin(kNvsNamespace, false);
    int updated = 0;

    for (const auto &f : kFields) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, f.envKey);
        if (!item || !cJSON_IsString(item) || !item->valuestring) continue;
        const std::string newVal(item->valuestring);
        if (newVal.empty()) continue;

        if ((strcmp(f.envKey, "WIFI_SSID") == 0 || strcmp(f.envKey, "WIFI_PASSWORD") == 0) &&
            this->*(f.member) != newVal && outWifiChanged) {
            *outWifiChanged = true;
        }
        this->*(f.member) = newVal;
        if (nvsOk) {
            prefs.putString(f.nvsKey, newVal.c_str());
        }
        ++updated;
    }

    if (nvsOk) prefs.end();
    cJSON_Delete(root);
    Serial.printf("[Secrets] Applied & persisted %d encrypted .env field(s) to NVS\n", updated);
    return updated;
}

bool RuntimeSecrets::encryptEnvPayload(const std::string &pin, const std::string &macLower,
                                       const std::string &plaintext, std::string &outSaltB64,
                                       std::string &outIvB64, std::string &outDataB64) {
    uint8_t salt[16];
    uint8_t iv[12];
    uint8_t key[32];
    esp_fill_random(salt, sizeof(salt));
    esp_fill_random(iv, sizeof(iv));

    if (!deriveAes256Key(pin, macLower, salt, key)) return false;

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_GCM);

    psa_key_id_t keyId = 0;
    if (psa_import_key(&attr, key, sizeof(key), &keyId) != PSA_SUCCESS) {
        memset(key, 0, sizeof(key));
        return false;
    }
    memset(key, 0, sizeof(key));

    const size_t outCap = plaintext.size() + 16;
    uint8_t *ctBuf = static_cast<uint8_t *>(
        heap_caps_malloc(outCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!ctBuf) ctBuf = static_cast<uint8_t *>(malloc(outCap));
    if (!ctBuf) {
        psa_destroy_key(keyId);
        return false;
    }

    size_t ctLen = 0;
    const psa_status_t st = psa_aead_encrypt(
        keyId, PSA_ALG_GCM, iv, sizeof(iv),
        reinterpret_cast<const uint8_t *>(kAadStr), kAadLen,
        reinterpret_cast<const uint8_t *>(plaintext.data()), plaintext.size(),
        ctBuf, outCap, &ctLen);
    psa_destroy_key(keyId);

    bool ok = (st == PSA_SUCCESS && ctLen == plaintext.size() + 16);
    if (ok) {
        outSaltB64 = b64Encode(salt, sizeof(salt));
        outIvB64 = b64Encode(iv, sizeof(iv));
        outDataB64 = b64Encode(ctBuf, ctLen);
    }
    free(ctBuf);
    return ok;
}

bool RuntimeSecrets::decryptEnvPayload(const std::string &pin, const std::string &macLower,
                                       const std::string &saltB64, const std::string &ivB64,
                                       const std::string &dataB64, std::string &outPlaintext) {
    std::vector<uint8_t> salt, iv, ct;
    if (!b64Decode(saltB64, salt) || salt.size() != 16) return false;
    if (!b64Decode(ivB64, iv) || iv.size() != 12) return false;
    if (!b64Decode(dataB64, ct) || ct.size() < 16) return false;

    uint8_t key[32];
    if (!deriveAes256Key(pin, macLower, salt.data(), key)) return false;

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_GCM);

    psa_key_id_t keyId = 0;
    if (psa_import_key(&attr, key, sizeof(key), &keyId) != PSA_SUCCESS) {
        memset(key, 0, sizeof(key));
        return false;
    }
    memset(key, 0, sizeof(key));

    const size_t ptCap = ct.size();
    uint8_t *ptBuf = static_cast<uint8_t *>(
        heap_caps_malloc(ptCap + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!ptBuf) ptBuf = static_cast<uint8_t *>(malloc(ptCap + 1));
    if (!ptBuf) {
        psa_destroy_key(keyId);
        return false;
    }

    size_t ptLen = 0;
    const psa_status_t st = psa_aead_decrypt(
        keyId, PSA_ALG_GCM, iv.data(), iv.size(),
        reinterpret_cast<const uint8_t *>(kAadStr), kAadLen,
        ct.data(), ct.size(), ptBuf, ptCap, &ptLen);
    psa_destroy_key(keyId);

    bool ok = (st == PSA_SUCCESS);
    if (ok) {
        outPlaintext.assign(reinterpret_cast<const char *>(ptBuf), ptLen);
    }
    memset(ptBuf, 0, ptCap + 1);
    free(ptBuf);
    return ok;
}
