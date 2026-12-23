#pragma once

#include "app_settings.h"
#include <esp_ns.h>
#include <esp_vad.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <stdint.h>
#include <string>
#include <vector>

class NetworkClient;
class TtsEngine;

enum class ChatEventType : uint8_t {
    STATUS,
    USER_DRAFT,
    USER_MESSAGE,
    ASSISTANT_DELTA,
    ASSISTANT_MESSAGE,
    DONE,
};

struct ChatEvent {
    ChatEventType type;
    char text[256];
};

class VoiceChat {
  public:
    bool begin(const AppSettings &settings);
    void setTtsEngine(TtsEngine *tts) { tts_ = tts; }
    void setPlaybackActive(bool active) { playbackActive_ = active; }
    bool isPlaybackActive() const { return playbackActive_; }
    using AudioStreamSink = void (*)(const int16_t *pcm, size_t samples, void *ctx);
    void setCompanionStreamSink(AudioStreamSink sink, void *ctx) {
        companionSink_ = sink;
        companionSinkCtx_ = ctx;
    }
    void setSuppressLiveStt(bool suppress) { suppressLiveStt_ = suppress; }
    size_t recordedSamples() const { return recordedSamples_; }
    uint32_t recordedDurationMs() const {
        return (settings_.sampleRate > 0)
                   ? static_cast<uint32_t>((recordedSamples_ * 1000ULL) / settings_.sampleRate)
                   : 0;
    }
    void connectWiFi();
    bool isWiFiConnected() const;
    bool hasApiConfig() const;

    void startRecording();
    void stopRecording();
    void onAudioFrame(const int16_t *pcm, size_t samples, vad_state_t vad);

    void tickListening(uint32_t nowMs);

    bool isRecording() const { return recording_; }
    bool isRecordingFinished() const { return recordDone_; }
    bool hasDetectedSpeech() const { return speechConfirmed_; }
    bool hasValidSpeech() const;

    bool startProcessing();
    bool startSpeakText(const std::string &text, bool isError = false);
    void abortProcessing();
    bool isProcessing() const { return processing_; }
    bool pollEvent(ChatEvent &out);

  private:
    struct HistoryTurn {
        std::string role;
        std::string content;
    };

    struct StreamContext {
        bool directAudio = false;
        bool deferDisplay = false;
        bool parsedHeader = false;
        bool firstToken = true;
        uint32_t startMs = 0;
        std::string headerBuf;
        std::string userTranscript;
        std::string assistantReply;
    };

    enum class WorkerMode : uint8_t {
        NONE,
        CHAT,
        SPEAK_ONLY,
    };

    static void liveSttTaskEntry(void *arg);
    static void workerTaskEntry(void *arg);

    void runLiveStt();
    void runWorkerLoop();
    void runWorker();
    void runDirectAudioTurn(const char *fallbackErrMsg = nullptr);
    void finalizeAssistantReply(const std::string &userText, std::string &reply);
    void runSpeakOnly();
    void speakReplyIfReady(const std::string &text, bool syncText, bool isError = false);
    void reportError(const std::string &msg);
    void postEvent(ChatEventType type, const std::string &text = "");
    void postDeltaChunked(const std::string &chunk);

    bool hasLocalSttConfig() const;
    bool hasVolcLlmConfig() const;
    bool hasDefaultLlmConfig() const;
    bool hasVolcSttConfig() const;
    bool hasDefaultSttConfig() const;
    bool useVolcLlm() const;
    bool useVolcStt() const;
    bool isSttRateLimited(uint32_t nowMs);
    void markSttRateLimited(uint32_t nowMs);

    size_t denoiseFrame(const int16_t *in, size_t samples, int16_t *out, size_t outCap);
    void updateNoiseFloor(float frameDb, vad_state_t vad, bool idleMode);

    uint8_t *buildWavPsram(size_t sampleCount, size_t &outWavBytes, uint32_t &outSampleRate) const;
    bool transcribePrimary(size_t sampleCount, std::string &outText, std::string &outErr,
                           int *outHttpCode = nullptr);
    bool transcribeSlice(size_t sampleCount, std::string &outText, std::string &outErr,
                         bool useLocalEndpoint = false, int *outHttpCode = nullptr);
    bool transcribeSliceVolcengine(size_t sampleCount, std::string &outText, std::string &outErr,
                                   int *outHttpCode = nullptr);
    bool queryLLM(const std::string &userText, std::string &outReply, std::string &outErr);
    bool queryLLMDirectAudio(std::string &outUserText, std::string &outReply, std::string &outErr);
    bool executeLlmPost(const char *url, const char *apiKey, const char *payload, size_t payloadLen,
                        StreamContext &ctx, std::string &outErr,
                        int *outHttpCode = nullptr, std::string *outErrorBody = nullptr);

    bool readSseStream(NetworkClient &stream, bool isChunked, StreamContext &ctx);
    bool handleSseLine(const std::string &line, StreamContext &ctx);
    void feedAssistantContent(const std::string &chunk, StreamContext &ctx);
    void pushHistory(const std::string &userText, const std::string &reply);
    static float computeRmsDb(const int16_t *pcm, size_t samples);
    static bool isHallucination(const std::string &text);
    static void writeWavHeader(uint8_t *dst, uint32_t sampleRate, uint32_t pcmBytes);

    AppSettings settings_;
    int16_t *pcmBuf_ = nullptr;
    size_t maxSamples_ = 0;
    volatile size_t recordedSamples_ = 0;
    volatile size_t lastSpeechSample_ = 0;
    volatile size_t activeSpeechSamples_ = 0;
    volatile size_t contSpeechSamples_ = 0;

    int16_t *preRollBuf_ = nullptr;
    size_t preRollCap_ = 0;
    size_t preRollWrite_ = 0;
    size_t preRollFilled_ = 0;

    // Continuous 10 ms WebRTC NS Pro denoiser
    static constexpr size_t NS_FRAME_SAMPLES = 160;
    ns_handle_t nsInst_ = nullptr;
    int16_t nsInBuf_[NS_FRAME_SAMPLES] = {0};
    size_t nsInCount_ = 0;
    int16_t nsOutBuf_[640] = {0};

    // Adaptive ambient noise floor & foreground speech envelope (dBFS)
    float noiseFloorDb_ = -58.0f;
    float speechPeakDb_ = -90.0f;
    float winMinDb_ = 0.0f;
    uint16_t winFrames_ = 0;

    volatile bool recording_ = false;
    volatile bool recordDone_ = false;
    volatile bool wakeCleared_ = false;
    volatile bool speechConfirmed_ = false;
    volatile uint32_t recordStartMs_ = 0;
    volatile uint32_t lastSpeechMs_ = 0;

    // Live STT while speaking & HTTP 429 auto-fallback state
    volatile bool liveSttBusy_ = false;
    volatile bool sttRateLimited_ = false;
    volatile uint32_t sttFallbackUntilMs_ = 0;
    bool volcThinkingUnsupported_ = false;
    volatile uint32_t recordingEpoch_ = 0;
    volatile uint32_t liveSnapEpoch_ = 0;
    volatile size_t liveSnapSamples_ = 0;
    volatile size_t lastTranscribedSamples_ = 0;
    uint32_t lastLiveSttMs_ = 0;
    std::string liveTranscript_;

    volatile bool processing_ = false;
    volatile bool abortRequested_ = false;
    volatile bool playbackActive_ = false;
    volatile bool suppressLiveStt_ = false;
    AudioStreamSink companionSink_ = nullptr;
    void *companionSinkCtx_ = nullptr;
    volatile WorkerMode workerMode_ = WorkerMode::NONE;
    TaskHandle_t workerTask_ = nullptr;
    TtsEngine *tts_ = nullptr;
    std::string pendingSpeakText_;
    bool pendingSpeakIsError_ = false;
    QueueHandle_t eventQueue_ = nullptr;
    std::vector<HistoryTurn> history_;
};
