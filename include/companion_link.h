#pragma once

#include "app_settings.h"
#include "audio_output.h"
#include "display_ui.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <stdint.h>
#include <string>

enum class CompanionEventType : uint8_t {
    CONNECTED,
    DISCONNECTED,
    SHOW_PIN,
    WIFI_RECONNECT,
    ARTWORK_READY,
    STATE,
    SUBTITLE,
    TOOL_STATUS,
    TTS_START,
    TEXT_DELTA,
    TTS_END,
    TTS_CANCEL,
    ERROR_MSG,
};

struct CompanionEvent {
    CompanionEventType type;
    FaceMode face;
    uint32_t sampleRate;
    bool flag;
    char text[256];
};

class CompanionLink {
  public:
    bool begin(const AppSettings &settings, AudioOutput &audioOut);

    bool isConnected() const { return connected_ && handshakeDone_; }
    bool isPlaybackActive() const { return spkActive_; }
    bool isTtsBusy() const { return ttsStreamOpen_ || spkActive_; }
    std::string peerName() const;

    bool pollEvent(CompanionEvent &out);

    void notifyWake(const char *word, const char *source, float confidence);
    void startAudioStream(uint32_t sampleRate);
    void pushMicPcm(const int16_t *pcm, size_t samples);
    void endAudioStream(uint32_t durationMs, const char *reason);
    void cancelAudioStream(const char *reason);
    void notifyBargeIn(const char *word);
    void stopPlayback();

    const uint16_t *artworkRgb565(int &outW, int &outH) const {
        outW = imgWidth_;
        outH = imgHeight_;
        return reinterpret_cast<const uint16_t *>(imgBuf_);
    }

  private:
    struct OutboundMsg {
        bool flushUplinkFirst;
        char json[256];
    };

    static void wsTaskEntry(void *arg);
    static void spkTaskEntry(void *arg);

    void runWsLoop();
    void runSpkLoop();

    void ensureNetworkServices();
    void sendDiscoveryBeacon();
    bool performWsHandshake(class NetworkClient &client);
    bool readWsFrame(class NetworkClient &client);
    void handleTextMessage(class NetworkClient &client, const char *json, size_t len);
    void handleBinaryMessage(const uint8_t *data, size_t len);

    bool sendWsFrame(class NetworkClient &client, uint8_t opcode, const uint8_t *payload, size_t len);
    void enqueueOutbound(const std::string &json, bool flushUplinkFirst = false);
    void postEvent(CompanionEventType type, const std::string &text = "",
                   FaceMode face = FaceMode::NEUTRAL, uint32_t sampleRate = 0, bool flag = false);

    size_t ringAvailable(size_t head, size_t tail, size_t cap) const;
    size_t ringFree(size_t head, size_t tail, size_t cap) const;
    size_t writeUplink(const uint8_t *data, size_t len);
    size_t readUplink(uint8_t *dst, size_t maxLen);
    void clearUplink();

    size_t writeDownlink(const uint8_t *data, size_t len);
    size_t readDownlink(uint8_t *dst, size_t maxLen);
    void clearDownlink();

    static FaceMode parseFaceMode(const char *s, FaceMode fallback = FaceMode::NEUTRAL);

    AppSettings settings_;
    AudioOutput *audioOut_ = nullptr;

    TaskHandle_t wsTask_ = nullptr;
    TaskHandle_t spkTask_ = nullptr;
    QueueHandle_t eventQueue_ = nullptr;
    QueueHandle_t outQueue_ = nullptr;

    // PSRAM ring buffers for non-blocking mic uplink & jitter-free speaker downlink
    static constexpr size_t UPLINK_RING_BYTES = 65536;    // ~2.0 s @ 16 kHz 16-bit
    static constexpr size_t DOWNLINK_RING_BYTES = 131072; // ~4.0 s @ 16 kHz 16-bit
    static constexpr size_t RX_FRAME_MAX = 16384;
    static constexpr size_t ARTWORK_MAX_BYTES = 200 * 200 * 2; // Up to 200x200 RGB565 in PSRAM

    uint8_t *upRing_ = nullptr;
    volatile size_t upHead_ = 0;
    volatile size_t upTail_ = 0;

    uint8_t *downRing_ = nullptr;
    volatile size_t downHead_ = 0;
    volatile size_t downTail_ = 0;

    uint8_t *rxBuf_ = nullptr;
    uint8_t *imgBuf_ = nullptr;
    size_t imgExpectedBytes_ = 0;
    size_t imgReceivedBytes_ = 0;
    int imgWidth_ = 0;
    int imgHeight_ = 0;
    char imgCaption_[128] = {0};

    portMUX_TYPE ringMux_ = portMUX_INITIALIZER_UNLOCKED;

    volatile bool started_ = false;
    volatile bool servicesReady_ = false;
    volatile bool connected_ = false;
    volatile bool handshakeDone_ = false;
    volatile bool uplinkStreaming_ = false;
    volatile bool ttsStreamOpen_ = false;
    volatile bool ttsEndReceived_ = false;
    volatile bool spkActive_ = false;
    volatile bool playbackAbort_ = false;
    volatile uint32_t ttsTargetSampleRate_ = 16000;
    uint16_t uplinkSeq_ = 0;
    uint32_t lastBeaconMs_ = 0;
    uint32_t lastActivityMs_ = 0;

    char peerNameBuf_[64] = {0};
    char sessionPin_[8] = {0};
};
