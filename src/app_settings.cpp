#include "app_settings.h"
#include "embedded_settings.h"
#include <Arduino.h>
#include <cJSON.h>

namespace {

int getInt(const cJSON *obj, const char *key, int fallback) {
    if (!obj) return fallback;
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (item && cJSON_IsNumber(item)) ? item->valueint : fallback;
}

float getFloat(const cJSON *obj, const char *key, float fallback) {
    if (!obj) return fallback;
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (item && cJSON_IsNumber(item)) ? static_cast<float>(item->valuedouble) : fallback;
}

bool getBool(const cJSON *obj, const char *key, bool fallback) {
    if (!obj) return fallback;
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (item && cJSON_IsBool(item)) ? cJSON_IsTrue(item) : fallback;
}

std::string getString(const cJSON *obj, const char *key, const std::string &fallback) {
    if (!obj) return fallback;
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (item && cJSON_IsString(item) && item->valuestring) ? std::string(item->valuestring) : fallback;
}

}  // namespace

bool AppSettings::load() {
    cJSON *root = cJSON_Parse(kEmbeddedSettingsJson);
    if (!root) {
        Serial.println("[Settings] Failed to parse embedded settings.json, using defaults");
        wakePhrases = {
            {1, "xiao zhi xiao zhi", "小智小智"},
            {2, "ni hao xiao zhi", "你好小智"},
        };
        return false;
    }

    const cJSON *lcd = cJSON_GetObjectItemCaseSensitive(root, "lcd");
    lcdBrightness = static_cast<uint8_t>(getInt(lcd, "brightness", lcdBrightness));
    lcdRotation = static_cast<uint8_t>(getInt(lcd, "rotation", lcdRotation));
    const int sleepMs = getInt(lcd, "sleep_timeout_ms", static_cast<int>(lcdSleepTimeoutMs));
    lcdSleepTimeoutMs = (sleepMs <= 0) ? 0U : static_cast<uint32_t>(sleepMs);
    int fadeMs = getInt(lcd, "fade_out_ms", static_cast<int>(lcdFadeOutMs));
    if (fadeMs < 0) fadeMs = 0;
    if (fadeMs > 5000) fadeMs = 5000;
    lcdFadeOutMs = static_cast<uint32_t>(fadeMs);

    const cJSON *audio = cJSON_GetObjectItemCaseSensitive(root, "audio");
    sampleRate = static_cast<uint32_t>(getInt(audio, "sample_rate", sampleRate));
    uploadSampleRate = static_cast<uint32_t>(getInt(audio, "upload_sample_rate", uploadSampleRate));
    micGainShift = static_cast<uint8_t>(getInt(audio, "mic_gain_shift", micGainShift));
    hpfEnabled = getBool(audio, "hpf_enabled", hpfEnabled);
    nsEnabled = getBool(audio, "ns_enabled", nsEnabled);
    nsMode = getInt(audio, "ns_mode", nsMode);

    const cJSON *wake = cJSON_GetObjectItemCaseSensitive(root, "wake");
    modelPartition = getString(wake, "model_partition", modelPartition);
    wakenetMode = getInt(wake, "wakenet_mode", wakenetMode);
    wakenetThreshold = getFloat(wake, "wakenet_threshold", wakenetThreshold);
    customWakeThreshold = getFloat(wake, "custom_wake_threshold", customWakeThreshold);
    customWakeDurationMs = getInt(wake, "custom_wake_duration_ms", customWakeDurationMs);

    wakePhrases.clear();
    const cJSON *phrases = wake ? cJSON_GetObjectItemCaseSensitive(wake, "phrases") : nullptr;
    if (phrases && cJSON_IsArray(phrases)) {
        const cJSON *entry = nullptr;
        cJSON_ArrayForEach(entry, phrases) {
            WakePhraseConfig cfg;
            cfg.id = getInt(entry, "id", 0);
            cfg.pinyin = getString(entry, "pinyin", "");
            cfg.display = getString(entry, "display", "");
            if (cfg.id > 0 && !cfg.pinyin.empty()) {
                if (cfg.display.empty()) cfg.display = cfg.pinyin;
                wakePhrases.push_back(cfg);
            }
        }
    }
    if (wakePhrases.empty()) {
        wakePhrases = {
            {1, "xiao zhi xiao zhi", "小智小智"},
            {2, "ni hao xiao zhi", "你好小智"},
        };
    }

    const cJSON *vad = cJSON_GetObjectItemCaseSensitive(root, "vad");
    vadMode = getInt(vad, "mode", vadMode);
    vadMinNoiseMs = getInt(vad, "min_noise_ms", vadMinNoiseMs);
    vadNetThreshold = getFloat(vad, "vadnet_threshold", vadNetThreshold);
    vadEnergyThresholdDb = getFloat(vad, "energy_threshold_db", vadEnergyThresholdDb);
    snrMarginDb = getFloat(vad, "snr_margin_db", snrMarginDb);
    speechDropDb = getFloat(vad, "speech_drop_db", speechDropDb);
    wakeGuardMs = static_cast<uint32_t>(getInt(vad, "wake_guard_ms", wakeGuardMs));
    preRollMs = static_cast<uint32_t>(getInt(vad, "pre_roll_ms", preRollMs));
    minSpeechMs = static_cast<uint32_t>(getInt(vad, "min_speech_ms", minSpeechMs));
    minContinueSpeechMs = static_cast<uint32_t>(getInt(vad, "min_continue_speech_ms", minContinueSpeechMs));
    silenceTimeoutMs = static_cast<uint32_t>(getInt(vad, "silence_timeout_ms", silenceTimeoutMs));
    noSpeechTimeoutMs = static_cast<uint32_t>(getInt(vad, "no_speech_timeout_ms", noSpeechTimeoutMs));
    minRecordMs = static_cast<uint32_t>(getInt(vad, "min_record_ms", minRecordMs));
    maxRecordMs = static_cast<uint32_t>(getInt(vad, "max_record_ms", maxRecordMs));

    const cJSON *tts = cJSON_GetObjectItemCaseSensitive(root, "tts");
    ttsEnabled = getBool(tts, "enabled", ttsEnabled);
    ttsProvider = getString(tts, "provider", ttsProvider);
    ttsLocalPartition = getString(tts, "local_partition", ttsLocalPartition);
    ttsLocalSpeed = getInt(tts, "local_speed", ttsLocalSpeed);
    ttsSpeechSpeed = getFloat(tts, "speech_speed", ttsSpeechSpeed);
    if (ttsSpeechSpeed < 0.5f) ttsSpeechSpeed = 0.5f;
    if (ttsSpeechSpeed > 2.0f) ttsSpeechSpeed = 2.0f;
    ttsTextSyncSpeed = getFloat(tts, "text_sync_speed", ttsTextSyncSpeed);
    if (ttsTextSyncSpeed < 0.5f) ttsTextSyncSpeed = 0.5f;
    if (ttsTextSyncSpeed > 2.5f) ttsTextSyncSpeed = 2.5f;
    ttsVolume = getInt(tts, "volume", ttsVolume);
    ttsSampleRate = static_cast<uint32_t>(getInt(tts, "sample_rate", ttsSampleRate));
    ttsModel = getString(tts, "model", ttsModel);
    ttsVoice = getString(tts, "voice", ttsVoice);
    ttsStylePrompt = getString(tts, "style_prompt", ttsStylePrompt);
    ttsWakeChime = getBool(tts, "wake_chime", ttsWakeChime);
    ttsSpeakGreeting = getBool(tts, "speak_greeting", ttsSpeakGreeting);

    const cJSON *chat = cJSON_GetObjectItemCaseSensitive(root, "chat");
    llmProvider = getString(chat, "llm_provider", llmProvider);
    sttProvider = getString(chat, "stt_provider", sttProvider);
    assistantName = getString(chat, "assistant_name", assistantName);
    greeting = getString(chat, "greeting", greeting);
    systemPrompt = getString(chat, "system_prompt", systemPrompt);
    maxHistoryTurns = getInt(chat, "max_history_turns", maxHistoryTurns);
    maxUiMessages = getInt(chat, "max_ui_messages", maxUiMessages);
    sttLanguage = getString(chat, "stt_language", sttLanguage);
    stt429Fallback = getBool(chat, "stt_429_fallback", stt429Fallback);
    const int sttCooldown = getInt(chat, "stt_fallback_cooldown_ms", static_cast<int>(sttFallbackCooldownMs));
    sttFallbackCooldownMs = (sttCooldown <= 0) ? 0U : static_cast<uint32_t>(sttCooldown);
    liveSttEnabled = getBool(chat, "live_stt_enabled", liveSttEnabled);
    liveSttIntervalMs = static_cast<uint32_t>(getInt(chat, "live_stt_interval_ms", liveSttIntervalMs));
    directAudio = getBool(chat, "direct_audio", directAudio);
    llmStream = getBool(chat, "llm_stream", llmStream);
    llmDisableThinking = getBool(chat, "llm_disable_thinking", llmDisableThinking);

    const cJSON *ui = cJSON_GetObjectItemCaseSensitive(root, "ui");
    bootText = getString(ui, "boot_text", bootText);
    streamCharDelayMs = static_cast<uint32_t>(getInt(ui, "stream_char_delay_ms", streamCharDelayMs));

    const cJSON *net = cJSON_GetObjectItemCaseSensitive(root, "network");
    wifiTimeoutMs = static_cast<uint32_t>(getInt(net, "wifi_timeout_ms", wifiTimeoutMs));
    httpTimeoutMs = static_cast<uint32_t>(getInt(net, "http_timeout_ms", httpTimeoutMs));

    const cJSON *phone = cJSON_GetObjectItemCaseSensitive(root, "phone");
    phoneEnabled = getBool(phone, "enabled", phoneEnabled);
    phoneDefaultTarget = getString(phone, "default_target", phoneDefaultTarget);
    phoneBleEnabled = getBool(phone, "ble_enabled", phoneBleEnabled);
    phoneBleName = getString(phone, "ble_name", phoneBleName);
    phoneAdbEnabled = getBool(phone, "adb_enabled", phoneAdbEnabled);
    int adbPort = getInt(phone, "adb_port", phoneAdbPort);
    if (adbPort < 1 || adbPort > 65535) adbPort = 5555;
    phoneAdbPort = static_cast<uint16_t>(adbPort);
    int adbTimeout = getInt(phone, "adb_timeout_ms", static_cast<int>(phoneAdbTimeoutMs));
    if (adbTimeout < 1000) adbTimeout = 1000;
    if (adbTimeout > 20000) adbTimeout = 20000;
    phoneAdbTimeoutMs = static_cast<uint32_t>(adbTimeout);

    cJSON_Delete(root);
    Serial.printf("[Settings] Loaded | gain=%u | ns=%d(m%d) | hpf=%d | vad_m=%d | sil=%lums\n",
                  micGainShift, nsEnabled ? 1 : 0, nsMode, hpfEnabled ? 1 : 0,
                  vadMode, static_cast<unsigned long>(silenceTimeoutMs));
    return true;
}
