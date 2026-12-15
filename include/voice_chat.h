#pragma once

#include "app_settings.h"
#include <esp_vad.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <stdint.h>
#include <string>
#include <vector>

class NetworkClient;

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
    void connectWiFi();
    bool isWiFiConnected() const;
    bool hasApiConfig() const;

    void startRecording();
    void stopRecording();
    void onAudioFrame(const int16_t *pcm, size_t samples, vad_state_t vad);

    // Call periodically in LISTENING state to drive live background STT previews
    void tickListening(uint32_t nowMs);

    bool isRecording() const { return recording_; }
    bool isRecordingFinished() const { return recordDone_; }
    bool hasDetectedSpeech() const { return speechConfirmed_; }
    bool hasValidSpeech() const;

    bool startProcessing();
    bool pollEvent(ChatEvent &out);

  private:
    struct HistoryTurn {
        std::string role;
        std::string content;
    };

    struct StreamContext {
        bool directAudio = false;
        bool parsedHeader = false;
        bool firstToken = true;
        uint32_t startMs = 0;
        std::string headerBuf;
        std::string userTranscript;
        std::string assistantReply;
    };

    static void liveSttTaskEntry(void *arg);
    static void workerTaskEntry(void *arg);

    void runLiveStt();
    void runWorker();
    void postEvent(ChatEventType type, const std::string &text = "");
    void postDeltaChunked(const std::string &chunk);

    uint8_t *buildWavPsram(size_t sampleCount, size_t &outWavBytes, uint32_t &outSampleRate) const;
    bool transcribeSlice(size_t sampleCount, std::string &outText, std::string &outErr);
    bool queryLLM(const std::string &userText, std::string &outReply, std::string &outErr);
    bool queryLLMDirectAudio(std::string &outUserText, std::string &outReply, std::string &outErr);
    bool executeLlmPost(const char *payload, size_t payloadLen, StreamContext &ctx, std::string &outErr);

    bool readSseStream(NetworkClient &stream, bool isChunked, StreamContext &ctx);
    bool handleSseLine(const std::string &line, StreamContext &ctx);
    void feedAssistantContent(const std::string &chunk, StreamContext &ctx);
    void pushHistory(const std::string &userText, const std::string &reply);
    static bool isHallucination(const std::string &text);
    static void writeWavHeader(uint8_t *dst, uint32_t sampleRate, uint32_t pcmBytes);

    AppSettings settings_;
    int16_t *pcmBuf_ = nullptr;
    size_t maxSamples_ = 0;
    volatile size_t recordedSamples_ = 0;
    volatile size_t lastSpeechSample_ = 0;
    volatile size_t activeSpeechSamples_ = 0;

    int16_t *preRollBuf_ = nullptr;
    size_t preRollCap_ = 0;
    size_t preRollWrite_ = 0;
    size_t preRollFilled_ = 0;

    volatile bool recording_ = false;
    volatile bool recordDone_ = false;
    volatile bool wakeCleared_ = false;
    volatile bool speechConfirmed_ = false;
    volatile uint32_t recordStartMs_ = 0;
    volatile uint32_t lastSpeechMs_ = 0;

    // Live STT while speaking
    volatile bool liveSttBusy_ = false;
    volatile size_t liveSnapSamples_ = 0;
    volatile size_t lastTranscribedSamples_ = 0;
    uint32_t lastLiveSttMs_ = 0;
    std::string liveTranscript_;

    volatile bool processing_ = false;
    QueueHandle_t eventQueue_ = nullptr;
    std::vector<HistoryTurn> history_;
};
