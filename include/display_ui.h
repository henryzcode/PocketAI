#pragma once

#include <stdint.h>
#include <string>
#include <vector>

enum class ChatRole : uint8_t {
    ASSISTANT,
    USER,
};

struct ChatMessage {
    ChatRole role;
    std::string text;
};

class DisplayUI {
  public:
    void begin(uint8_t brightness, uint8_t rotation);
    void setAssistantName(const std::string &name);
    void setMaxMessages(size_t maxCount);

    void showBoot(const char *text = "加载中……");
    void showError(const char *line1, const char *line2 = nullptr);

    void addMessage(ChatRole role, const std::string &text);
    void setLiveUserMessage(const std::string &text);
    void clearLiveUserMessage();
    void appendAssistantStream(const std::string &delta);
    void tickStream(uint32_t nowMs, uint32_t charDelayMs);
    void finishAssistantStream();
    bool hasPendingStream() const { return !streamQueue_.empty(); }

    void setStatus(const std::string &headerStatus, const std::string &footerHint);
    void setAudioLevel(float dbFs, bool active);
    void renderChat();

  private:
    std::vector<std::string> wrapUtf8(const std::string &text, int maxWidthPx);

    std::string assistantName_ = "小智";
    std::string headerStatus_ = "待机";
    std::string footerHint_;
    std::vector<ChatMessage> messages_;
    size_t maxMessages_ = 12;

    bool liveUserBubble_ = false;
    bool streamingBubble_ = false;
    std::string streamQueue_;
    uint32_t lastCharMs_ = 0;

    float levelNorm_ = 0.0f;
    bool levelActive_ = false;
    int lastBarWidth_ = -1;
    bool chatVisible_ = false;
};
