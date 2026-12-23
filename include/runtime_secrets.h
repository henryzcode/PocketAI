#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

struct RuntimeSecrets {
    std::string wifiSsid;
    std::string wifiPassword;

    std::string sttApiUrl;
    std::string sttApiKey;
    std::string sttModel;

    std::string localSttApiUrl;
    std::string localSttApiKey;
    std::string localSttModel;

    std::string llmApiUrl;
    std::string llmApiKey;
    std::string llmModel;

    std::string ttsApiUrl;
    std::string ttsApiKey;
    std::string ttsModel;
    std::string ttsVoice;

    std::string volcLlmApiUrl;
    std::string volcLlmApiKey;
    std::string volcLlmModel;
    std::string volcAppId;
    std::string volcAccessToken;
    std::string volcSttApiUrl;
    std::string volcSttAppId;
    std::string volcSttAccessToken;
    std::string volcSttResourceId;
    std::string volcTtsApiUrl;
    std::string volcTtsAppId;
    std::string volcTtsAccessToken;
    std::string volcTtsResourceId;
    std::string volcTtsCluster;
    std::string volcTtsVoice;

    std::string companionPin;

    static RuntimeSecrets &instance();

    void begin(const std::string &defaultPin);
    std::string activePin(const std::string &fallbackPin) const;
    std::string exportEnvJson() const;
    int applyEnvJsonAndPersist(const char *json, size_t len, bool *outWifiChanged = nullptr);

    // Hardware-accelerated AES-256-GCM + SHA-256 (env-enc-v1): zero persistent RAM overhead
    static bool encryptEnvPayload(const std::string &pin, const std::string &macLower,
                                  const std::string &plaintext, std::string &outSaltB64,
                                  std::string &outIvB64, std::string &outDataB64);
    static bool decryptEnvPayload(const std::string &pin, const std::string &macLower,
                                  const std::string &saltB64, const std::string &ivB64,
                                  const std::string &dataB64, std::string &outPlaintext);
};

// Drop-in runtime overrides for compile-time SECRET_* macros in VoiceChat & TtsEngine
#ifndef POCKETAI_RAW_SECRETS_GEN
#define SECRET_WIFI_SSID (RuntimeSecrets::instance().wifiSsid.c_str())
#define SECRET_WIFI_PASSWORD (RuntimeSecrets::instance().wifiPassword.c_str())
#define SECRET_STT_API_URL (RuntimeSecrets::instance().sttApiUrl.c_str())
#define SECRET_STT_API_KEY (RuntimeSecrets::instance().sttApiKey.c_str())
#define SECRET_STT_MODEL (RuntimeSecrets::instance().sttModel.c_str())
#define SECRET_LOCAL_STT_API_URL (RuntimeSecrets::instance().localSttApiUrl.c_str())
#define SECRET_LOCAL_STT_API_KEY (RuntimeSecrets::instance().localSttApiKey.c_str())
#define SECRET_LOCAL_STT_MODEL (RuntimeSecrets::instance().localSttModel.c_str())
#define SECRET_LLM_API_URL (RuntimeSecrets::instance().llmApiUrl.c_str())
#define SECRET_LLM_API_KEY (RuntimeSecrets::instance().llmApiKey.c_str())
#define SECRET_LLM_MODEL (RuntimeSecrets::instance().llmModel.c_str())
#define SECRET_TTS_API_URL (RuntimeSecrets::instance().ttsApiUrl.c_str())
#define SECRET_TTS_API_KEY (RuntimeSecrets::instance().ttsApiKey.c_str())
#define SECRET_TTS_MODEL (RuntimeSecrets::instance().ttsModel.c_str())
#define SECRET_TTS_VOICE (RuntimeSecrets::instance().ttsVoice.c_str())
#define SECRET_VOLC_LLM_API_URL (RuntimeSecrets::instance().volcLlmApiUrl.c_str())
#define SECRET_VOLC_LLM_API_KEY (RuntimeSecrets::instance().volcLlmApiKey.c_str())
#define SECRET_VOLC_LLM_MODEL (RuntimeSecrets::instance().volcLlmModel.c_str())
#define SECRET_VOLC_APP_ID (RuntimeSecrets::instance().volcAppId.c_str())
#define SECRET_VOLC_ACCESS_TOKEN (RuntimeSecrets::instance().volcAccessToken.c_str())
#define SECRET_VOLC_STT_API_URL (RuntimeSecrets::instance().volcSttApiUrl.c_str())
#define SECRET_VOLC_STT_APP_ID (RuntimeSecrets::instance().volcSttAppId.c_str())
#define SECRET_VOLC_STT_ACCESS_TOKEN (RuntimeSecrets::instance().volcSttAccessToken.c_str())
#define SECRET_VOLC_STT_RESOURCE_ID (RuntimeSecrets::instance().volcSttResourceId.c_str())
#define SECRET_VOLC_TTS_API_URL (RuntimeSecrets::instance().volcTtsApiUrl.c_str())
#define SECRET_VOLC_TTS_APP_ID (RuntimeSecrets::instance().volcTtsAppId.c_str())
#define SECRET_VOLC_TTS_ACCESS_TOKEN (RuntimeSecrets::instance().volcTtsAccessToken.c_str())
#define SECRET_VOLC_TTS_RESOURCE_ID (RuntimeSecrets::instance().volcTtsResourceId.c_str())
#define SECRET_VOLC_TTS_CLUSTER (RuntimeSecrets::instance().volcTtsCluster.c_str())
#define SECRET_VOLC_TTS_VOICE (RuntimeSecrets::instance().volcTtsVoice.c_str())
#endif
