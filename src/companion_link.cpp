#include "companion_link.h"
#include "runtime_secrets.h"
#include <Arduino.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <string.h>

namespace {

// Minimal self-contained FIPS 180-4 SHA-1 for RFC 6455 WebSocket handshake
struct Sha1Ctx {
    uint32_t state[5];
    uint64_t bitCount;
    uint8_t buffer[64];
    size_t bufferLen;
};

inline uint32_t rotl32(uint32_t v, int bits) { return (v << bits) | (v >> (32 - bits)); }

void sha1Transform(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; ++i) {
        w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];

    for (int i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t temp = rotl32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotl32(b, 30);
        b = a;
        a = temp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

void sha1Compute(const uint8_t *data, size_t len, uint8_t digest[20]) {
    Sha1Ctx ctx;
    ctx.state[0] = 0x67452301u;
    ctx.state[1] = 0xEFCDAB89u;
    ctx.state[2] = 0x98BADCFEu;
    ctx.state[3] = 0x10325476u;
    ctx.state[4] = 0xC3D2E1F0u;
    ctx.bitCount = static_cast<uint64_t>(len) * 8ULL;
    ctx.bufferLen = 0;

    size_t offset = 0;
    while (len - offset >= 64) {
        sha1Transform(ctx.state, data + offset);
        offset += 64;
    }
    ctx.bufferLen = len - offset;
    if (ctx.bufferLen > 0) {
        memcpy(ctx.buffer, data + offset, ctx.bufferLen);
    }

    ctx.buffer[ctx.bufferLen++] = 0x80;
    if (ctx.bufferLen > 56) {
        memset(ctx.buffer + ctx.bufferLen, 0, 64 - ctx.bufferLen);
        sha1Transform(ctx.state, ctx.buffer);
        ctx.bufferLen = 0;
    }
    memset(ctx.buffer + ctx.bufferLen, 0, 56 - ctx.bufferLen);
    for (int i = 0; i < 8; ++i) {
        ctx.buffer[56 + i] = static_cast<uint8_t>((ctx.bitCount >> (56 - i * 8)) & 0xFFu);
    }
    sha1Transform(ctx.state, ctx.buffer);

    for (int i = 0; i < 5; ++i) {
        digest[i * 4] = static_cast<uint8_t>((ctx.state[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = static_cast<uint8_t>((ctx.state[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = static_cast<uint8_t>((ctx.state[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = static_cast<uint8_t>(ctx.state[i] & 0xFFu);
    }
}

std::string base64Encode(const uint8_t *data, size_t len) {
    static const char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
        const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTable[(triple >> 18) & 0x3F]);
        out.push_back(kTable[(triple >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kTable[(triple >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? kTable[triple & 0x3F] : '=');
    }
    return out;
}

bool readExact(NetworkClient &client, uint8_t *dst, size_t len, uint32_t timeoutMs) {
    size_t got = 0;
    const uint32_t startMs = millis();
    while (got < len) {
        if (!client.connected() && client.available() == 0) {
            return false;
        }
        const int avail = client.available();
        if (avail > 0) {
            const size_t want = len - got;
            const int n = client.read(dst + got, (static_cast<size_t>(avail) < want) ? avail : want);
            if (n > 0) {
                got += static_cast<size_t>(n);
                continue;
            }
        }
        if (millis() - startMs > timeoutMs) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return true;
}

bool writeAll(NetworkClient &client, const uint8_t *data, size_t len, uint32_t timeoutMs = 1500) {
    size_t sent = 0;
    const uint32_t startMs = millis();
    while (sent < len) {
        if (!client.connected()) {
            return false;
        }
        const size_t n = client.write(data + sent, len - sent);
        if (n > 0) {
            sent += n;
            continue;
        }
        if (millis() - startMs > timeoutMs) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return true;
}

std::string jsonEscape(const char *s) {
    if (!s) return "";
    std::string out;
    for (const char *p = s; *p; ++p) {
        switch (*p) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(*p) >= 0x20) {
                    out.push_back(*p);
                }
                break;
        }
    }
    return out;
}

}  // namespace

bool CompanionLink::begin(const AppSettings &settings, AudioOutput &audioOut) {
    settings_ = settings;
    audioOut_ = &audioOut;

    if (!settings_.companionEnabled) {
        Serial.println("[PocketLink] Disabled in settings.json");
        return false;
    }

    if (started_) {
        return true;
    }

    upRing_ = static_cast<uint8_t *>(
        heap_caps_malloc(UPLINK_RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    downRing_ = static_cast<uint8_t *>(
        heap_caps_malloc(DOWNLINK_RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    rxBuf_ = static_cast<uint8_t *>(
        heap_caps_malloc(RX_FRAME_MAX + 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    imgBuf_ = static_cast<uint8_t *>(
        heap_caps_malloc(ARTWORK_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!upRing_ || !downRing_ || !rxBuf_) {
        Serial.println("[PocketLink] PSRAM buffer allocation failed");
        return false;
    }

    eventQueue_ = xQueueCreateWithCaps(48, sizeof(CompanionEvent), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!eventQueue_) {
        eventQueue_ = xQueueCreate(48, sizeof(CompanionEvent));
    }
    outQueue_ = xQueueCreateWithCaps(24, sizeof(OutboundMsg), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!outQueue_) {
        outQueue_ = xQueueCreate(24, sizeof(OutboundMsg));
    }
    if (!eventQueue_ || !outQueue_) {
        Serial.println("[PocketLink] Queue allocation failed");
        return false;
    }

    BaseType_t okWs = xTaskCreatePinnedToCoreWithCaps(
        wsTaskEntry, "companion_ws", 8192, this, 3, &wsTask_, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (okWs != pdPASS) {
        okWs = xTaskCreatePinnedToCore(wsTaskEntry, "companion_ws", 6144, this, 3, &wsTask_, 0);
    }

    BaseType_t okSpk = xTaskCreatePinnedToCoreWithCaps(
        spkTaskEntry, "companion_spk", 4096, this, 6, &spkTask_, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (okSpk != pdPASS) {
        okSpk = xTaskCreatePinnedToCore(spkTaskEntry, "companion_spk", 4096, this, 6, &spkTask_, 0);
    }

    if (okWs != pdPASS || okSpk != pdPASS) {
        Serial.println("[PocketLink] Failed to start worker tasks");
        return false;
    }

    started_ = true;
    Serial.printf("[PocketLink] Ready | ws=:%u | beacon=:%u | mdns=%s.local\n",
                  settings_.companionWsPort, settings_.companionBeaconPort,
                  settings_.companionMdnsName.c_str());
    return true;
}

std::string CompanionLink::peerName() const {
    return std::string(peerNameBuf_);
}

bool CompanionLink::pollEvent(CompanionEvent &out) {
    if (!eventQueue_) return false;
    return xQueueReceive(eventQueue_, &out, 0) == pdTRUE;
}

void CompanionLink::postEvent(CompanionEventType type, const std::string &text,
                              FaceMode face, uint32_t sampleRate, bool flag) {
    if (!eventQueue_) return;
    CompanionEvent evt = {};
    evt.type = type;
    evt.face = face;
    evt.sampleRate = sampleRate;
    evt.flag = flag;
    if (!text.empty()) {
        strncpy(evt.text, text.c_str(), sizeof(evt.text) - 1);
        evt.text[sizeof(evt.text) - 1] = '\0';
    }
    if (xQueueSend(eventQueue_, &evt, 0) != pdTRUE) {
        CompanionEvent drop;
        xQueueReceive(eventQueue_, &drop, 0);
        xQueueSend(eventQueue_, &evt, 0);
    }
}

void CompanionLink::enqueueOutbound(const std::string &json, bool flushUplinkFirst) {
    if (!outQueue_ || !connected_) return;
    OutboundMsg msg = {};
    msg.flushUplinkFirst = flushUplinkFirst;
    strncpy(msg.json, json.c_str(), sizeof(msg.json) - 1);
    msg.json[sizeof(msg.json) - 1] = '\0';
    xQueueSend(outQueue_, &msg, 0);
}

void CompanionLink::notifyWake(const char *word, const char *source, float confidence) {
    if (!isConnected()) return;
    char buf[220];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"wake\",\"word\":\"%s\",\"source\":\"%s\",\"confidence\":%.2f}",
             jsonEscape(word ? word : "").c_str(),
             jsonEscape(source ? source : "").c_str(),
             static_cast<double>(confidence));
    enqueueOutbound(buf, false);
}

void CompanionLink::startAudioStream(uint32_t sampleRate) {
    if (!isConnected()) return;
    clearUplink();
    uplinkSeq_ = 0;
    uplinkStreaming_ = true;
    char buf[128];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"audio_start\",\"sample_rate\":%lu,\"channels\":1,\"bits\":16}",
             static_cast<unsigned long>(sampleRate));
    enqueueOutbound(buf, false);
}

void CompanionLink::pushMicPcm(const int16_t *pcm, size_t samples) {
    if (!isConnected() || !uplinkStreaming_ || !pcm || samples == 0) return;
    writeUplink(reinterpret_cast<const uint8_t *>(pcm), samples * sizeof(int16_t));
}

void CompanionLink::endAudioStream(uint32_t durationMs, const char *reason) {
    if (!isConnected()) return;
    uplinkStreaming_ = false;
    char buf[160];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"audio_end\",\"duration_ms\":%lu,\"reason\":\"%s\"}",
             static_cast<unsigned long>(durationMs),
             jsonEscape(reason ? reason : "vad_silence").c_str());
    enqueueOutbound(buf, true);
}

void CompanionLink::cancelAudioStream(const char *reason) {
    uplinkStreaming_ = false;
    clearUplink();
    if (!isConnected()) return;
    char buf[128];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"audio_cancel\",\"reason\":\"%s\"}",
             jsonEscape(reason ? reason : "no_speech").c_str());
    enqueueOutbound(buf, false);
}

void CompanionLink::notifyBargeIn(const char *word) {
    stopPlayback();
    if (!isConnected()) return;
    char buf[160];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"barge_in\",\"word\":\"%s\"}",
             jsonEscape(word ? word : "").c_str());
    enqueueOutbound(buf, false);
}

void CompanionLink::stopPlayback() {
    playbackAbort_ = true;
    ttsStreamOpen_ = false;
    ttsEndReceived_ = false;
    clearDownlink();
    if (audioOut_) {
        audioOut_->requestStop();
    }
}

size_t CompanionLink::ringAvailable(size_t head, size_t tail, size_t cap) const {
    return (head >= tail) ? (head - tail) : (cap - tail + head);
}

size_t CompanionLink::ringFree(size_t head, size_t tail, size_t cap) const {
    return cap - 1 - ringAvailable(head, tail, cap);
}

size_t CompanionLink::writeUplink(const uint8_t *data, size_t len) {
    if (!upRing_ || len == 0) return 0;
    portENTER_CRITICAL(&ringMux_);
    const size_t freeBytes = ringFree(upHead_, upTail_, UPLINK_RING_BYTES);
    const size_t toWrite = (len <= freeBytes) ? len : freeBytes;
    const size_t first = UPLINK_RING_BYTES - upHead_;
    const size_t part1 = (toWrite <= first) ? toWrite : first;
    if (part1 > 0) memcpy(upRing_ + upHead_, data, part1);
    if (toWrite > part1) memcpy(upRing_, data + part1, toWrite - part1);
    upHead_ = (upHead_ + toWrite) % UPLINK_RING_BYTES;
    portEXIT_CRITICAL(&ringMux_);
    return toWrite;
}

size_t CompanionLink::readUplink(uint8_t *dst, size_t maxLen) {
    if (!upRing_ || maxLen == 0) return 0;
    portENTER_CRITICAL(&ringMux_);
    const size_t avail = ringAvailable(upHead_, upTail_, UPLINK_RING_BYTES);
    const size_t toRead = (maxLen <= avail) ? maxLen : avail;
    const size_t first = UPLINK_RING_BYTES - upTail_;
    const size_t part1 = (toRead <= first) ? toRead : first;
    if (part1 > 0) memcpy(dst, upRing_ + upTail_, part1);
    if (toRead > part1) memcpy(dst + part1, upRing_, toRead - part1);
    upTail_ = (upTail_ + toRead) % UPLINK_RING_BYTES;
    portEXIT_CRITICAL(&ringMux_);
    return toRead;
}

void CompanionLink::clearUplink() {
    portENTER_CRITICAL(&ringMux_);
    upHead_ = 0;
    upTail_ = 0;
    portEXIT_CRITICAL(&ringMux_);
}

size_t CompanionLink::writeDownlink(const uint8_t *data, size_t len) {
    if (!downRing_ || len == 0) return 0;
    portENTER_CRITICAL(&ringMux_);
    const size_t freeBytes = ringFree(downHead_, downTail_, DOWNLINK_RING_BYTES);
    const size_t toWrite = (len <= freeBytes) ? len : freeBytes;
    const size_t first = DOWNLINK_RING_BYTES - downHead_;
    const size_t part1 = (toWrite <= first) ? toWrite : first;
    if (part1 > 0) memcpy(downRing_ + downHead_, data, part1);
    if (toWrite > part1) memcpy(downRing_, data + part1, toWrite - part1);
    downHead_ = (downHead_ + toWrite) % DOWNLINK_RING_BYTES;
    portEXIT_CRITICAL(&ringMux_);
    return toWrite;
}

size_t CompanionLink::readDownlink(uint8_t *dst, size_t maxLen) {
    if (!downRing_ || maxLen == 0) return 0;
    portENTER_CRITICAL(&ringMux_);
    const size_t avail = ringAvailable(downHead_, downTail_, DOWNLINK_RING_BYTES);
    // Keep reads 2-byte (int16_t sample) aligned
    size_t toRead = (maxLen <= avail) ? maxLen : avail;
    toRead &= ~static_cast<size_t>(1);
    const size_t first = DOWNLINK_RING_BYTES - downTail_;
    const size_t part1 = (toRead <= first) ? toRead : first;
    if (part1 > 0) memcpy(dst, downRing_ + downTail_, part1);
    if (toRead > part1) memcpy(dst + part1, downRing_, toRead - part1);
    downTail_ = (downTail_ + toRead) % DOWNLINK_RING_BYTES;
    portEXIT_CRITICAL(&ringMux_);
    return toRead;
}

void CompanionLink::clearDownlink() {
    portENTER_CRITICAL(&ringMux_);
    downHead_ = 0;
    downTail_ = 0;
    portEXIT_CRITICAL(&ringMux_);
}

FaceMode CompanionLink::parseFaceMode(const char *s, FaceMode fallback) {
    if (!s) return fallback;
    if (strcmp(s, "neutral") == 0) return FaceMode::NEUTRAL;
    if (strcmp(s, "listening") == 0) return FaceMode::LISTENING;
    if (strcmp(s, "thinking") == 0) return FaceMode::THINKING;
    if (strcmp(s, "speaking") == 0) return FaceMode::SPEAKING;
    if (strcmp(s, "happy") == 0) return FaceMode::HAPPY;
    if (strcmp(s, "sad") == 0) return FaceMode::SAD;
    if (strcmp(s, "angry") == 0) return FaceMode::ANGRY;
    if (strcmp(s, "sleepy") == 0) return FaceMode::SLEEPY;
    return fallback;
}

void CompanionLink::ensureNetworkServices() {
    if (servicesReady_ || WiFi.status() != WL_CONNECTED) return;
    const char *mdnsName = settings_.companionMdnsName.empty() ? "pocketai" : settings_.companionMdnsName.c_str();
    if (MDNS.begin(mdnsName)) {
        MDNS.addService("pocketai", "tcp", settings_.companionWsPort);
        MDNS.addServiceTxt("pocketai", "tcp", "proto", "1");
        MDNS.addServiceTxt("pocketai", "tcp", "sr", "16000");
        MDNS.addServiceTxt("pocketai", "tcp", "name", "PocketAI");
        Serial.printf("[PocketLink] mDNS advertising _pocketai._tcp on %s.local:%u (IP=%s)\n",
                      mdnsName, settings_.companionWsPort, WiFi.localIP().toString().c_str());
    } else {
        Serial.println("[PocketLink] mDNS start failed (UDP beacon still active)");
    }
    servicesReady_ = true;
}

void CompanionLink::sendDiscoveryBeacon() {
    if (WiFi.status() != WL_CONNECTED || settings_.companionBeaconPort == 0) return;

    WiFiUDP udp;
    const String ipStr = WiFi.localIP().toString();
    char payload[220];
    snprintf(payload, sizeof(payload),
             "{\"type\":\"pocketai_beacon\",\"proto\":1,\"name\":\"PocketAI\",\"ip\":\"%s\",\"ws_port\":%u,\"sample_rate\":%lu}",
             ipStr.c_str(), settings_.companionWsPort,
             static_cast<unsigned long>(settings_.sampleRate));
    const size_t len = strlen(payload);

    // 1) Broadcast on local subnet
    IPAddress bcast(255, 255, 255, 255);
    if (udp.beginPacket(bcast, settings_.companionBeaconPort)) {
        udp.write(reinterpret_cast<const uint8_t *>(payload), len);
        udp.endPacket();
    }

    // 2) Direct unicast to WiFi gateway IP (phone's own IP when on iPhone/Android Personal Hotspot!)
    const IPAddress gw = WiFi.gatewayIP();
    if (gw != IPAddress(0, 0, 0, 0) && gw != WiFi.localIP()) {
        if (udp.beginPacket(gw, settings_.companionBeaconPort)) {
            udp.write(reinterpret_cast<const uint8_t *>(payload), len);
            udp.endPacket();
        }
    }
}

bool CompanionLink::performWsHandshake(NetworkClient &client) {
    client.setTimeout(2000);
    std::string req;
    req.reserve(1024);
    const uint32_t startMs = millis();

    while (millis() - startMs < 2000) {
        while (client.available() > 0) {
            const int c = client.read();
            if (c < 0) break;
            req.push_back(static_cast<char>(c));
            if (req.size() >= 4 && req.compare(req.size() - 4, 4, "\r\n\r\n") == 0) {
                goto header_done;
            }
            if (req.size() > 2048) {
                return false;
            }
        }
        if (!client.connected()) return false;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return false;

header_done:
    // Case-insensitive search for Sec-WebSocket-Key header
    std::string wsKey;
    size_t pos = 0;
    while (pos < req.size()) {
        size_t eol = req.find("\r\n", pos);
        if (eol == std::string::npos) break;
        std::string line = req.substr(pos, eol - pos);
        pos = eol + 2;
        if (line.size() > 18 && strncasecmp(line.c_str(), "Sec-WebSocket-Key:", 18) == 0) {
            size_t vStart = 18;
            while (vStart < line.size() && (line[vStart] == ' ' || line[vStart] == '\t')) ++vStart;
            size_t vEnd = line.size();
            while (vEnd > vStart && (line[vEnd - 1] == ' ' || line[vEnd - 1] == '\t')) --vEnd;
            wsKey = line.substr(vStart, vEnd - vStart);
            break;
        }
    }

    if (wsKey.empty()) {
        const char *bad = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
        writeAll(client, reinterpret_cast<const uint8_t *>(bad), strlen(bad), 500);
        return false;
    }

    const std::string concat = wsKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    uint8_t digest[20];
    sha1Compute(reinterpret_cast<const uint8_t *>(concat.data()), concat.size(), digest);
    const std::string acceptKey = base64Encode(digest, sizeof(digest));

    std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + acceptKey + "\r\n\r\n";
    return writeAll(client, reinterpret_cast<const uint8_t *>(resp.data()), resp.size(), 1000);
}

bool CompanionLink::sendWsFrame(NetworkClient &client, uint8_t opcode, const uint8_t *payload, size_t len) {
    uint8_t hdr[10];
    size_t hdrLen = 0;
    hdr[0] = 0x80u | (opcode & 0x0Fu);
    if (len < 126) {
        hdr[1] = static_cast<uint8_t>(len);
        hdrLen = 2;
    } else if (len <= 65535) {
        hdr[1] = 126;
        hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFFu);
        hdr[3] = static_cast<uint8_t>(len & 0xFFu);
        hdrLen = 4;
    } else {
        hdr[1] = 127;
        for (int i = 0; i < 8; ++i) {
            hdr[2 + i] = (i < 4) ? 0 : static_cast<uint8_t>((len >> ((7 - i) * 8)) & 0xFFu);
        }
        hdrLen = 10;
    }
    if (!writeAll(client, hdr, hdrLen)) return false;
    if (len > 0 && payload) {
        if (!writeAll(client, payload, len)) return false;
    }
    return true;
}

bool CompanionLink::readWsFrame(NetworkClient &client) {
    uint8_t hdr[2];
    if (!readExact(client, hdr, 2, 1500)) return false;

    const uint8_t opcode = hdr[0] & 0x0Fu;
    const bool masked = (hdr[1] & 0x80u) != 0;
    uint64_t payloadLen = hdr[1] & 0x7Fu;

    if (payloadLen == 126) {
        uint8_t ext[2];
        if (!readExact(client, ext, 2, 1000)) return false;
        payloadLen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
    } else if (payloadLen == 127) {
        uint8_t ext[8];
        if (!readExact(client, ext, 8, 1000)) return false;
        payloadLen = 0;
        for (int i = 0; i < 8; ++i) {
            payloadLen = (payloadLen << 8) | ext[i];
        }
    }

    uint8_t maskKey[4] = {0};
    if (masked) {
        if (!readExact(client, maskKey, 4, 1000)) return false;
    }

    if (payloadLen > RX_FRAME_MAX) {
        // Drain oversized frame cleanly without OOM
        uint8_t sink[256];
        uint64_t rem = payloadLen;
        while (rem > 0) {
            const size_t chunk = (rem > sizeof(sink)) ? sizeof(sink) : static_cast<size_t>(rem);
            if (!readExact(client, sink, chunk, 1500)) return false;
            rem -= chunk;
        }
        Serial.printf("[PocketLink] Dropped oversized frame (%llu B)\n",
                      static_cast<unsigned long long>(payloadLen));
        return true;
    }

    const size_t len = static_cast<size_t>(payloadLen);
    if (len > 0) {
        if (!readExact(client, rxBuf_, len, 2000)) return false;
        if (masked) {
            for (size_t i = 0; i < len; ++i) {
                rxBuf_[i] ^= maskKey[i & 3u];
            }
        }
    }
    rxBuf_[len] = '\0';
    lastActivityMs_ = millis();

    if (opcode == 0x08) {
        // Close frame
        sendWsFrame(client, 0x08, nullptr, 0);
        return false;
    } else if (opcode == 0x09) {
        // Ping -> Pong
        return sendWsFrame(client, 0x0A, rxBuf_, len);
    } else if (opcode == 0x0A) {
        // Pong
        return true;
    } else if (opcode == 0x01) {
        handleTextMessage(client, reinterpret_cast<const char *>(rxBuf_), len);
    } else if (opcode == 0x02) {
        handleBinaryMessage(rxBuf_, len);
    }
    return true;
}

void CompanionLink::handleTextMessage(NetworkClient &client, const char *json, size_t len) {
    if (!json || len == 0) return;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return;

    const cJSON *typeItem = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!typeItem || !cJSON_IsString(typeItem) || !typeItem->valuestring) {
        cJSON_Delete(root);
        return;
    }
    const char *type = typeItem->valuestring;

    auto getStr = [&](const char *key, const char *def = "") -> const char * {
        const cJSON *it = cJSON_GetObjectItemCaseSensitive(root, key);
        return (it && cJSON_IsString(it) && it->valuestring) ? it->valuestring : def;
    };

    auto getMacLower = []() -> std::string {
        String m = WiFi.macAddress();
        m.toLowerCase();
        return std::string(m.c_str());
    };

    auto decryptWithSessionOrFallback = [&](const char *salt, const char *iv, const char *data,
                                            std::string &outPlaintext, std::string &outMatchedPin) -> bool {
        const std::string mac = getMacLower();
        if (sessionPin_[0] != '\0') {
            const std::string sPin(sessionPin_);
            if (RuntimeSecrets::decryptEnvPayload(sPin, mac, salt, iv, data, outPlaintext)) {
                outMatchedPin = sPin;
                return true;
            }
        }
        const std::string fbPin = RuntimeSecrets::instance().activePin(settings_.companionPairPin);
        if (!fbPin.empty() && fbPin != sessionPin_) {
            if (RuntimeSecrets::decryptEnvPayload(fbPin, mac, salt, iv, data, outPlaintext)) {
                outMatchedPin = fbPin;
                return true;
            }
        }
        return false;
    };

    if (strcmp(type, "hello") == 0) {
        const char *device = getStr("device", "");
        const char *app = getStr("app", "PocketApp");
        const char *label = (device[0] != '\0') ? device : app;
        strncpy(peerNameBuf_, label, sizeof(peerNameBuf_) - 1);
        peerNameBuf_[sizeof(peerNameBuf_) - 1] = '\0';
        handshakeDone_ = true;

        // Generate a fresh 6-digit random pairing PIN for this session and display it on screen
        snprintf(sessionPin_, sizeof(sessionPin_), "%06lu",
                 static_cast<unsigned long>(esp_random() % 1000000UL));

        const std::string mac = getMacLower();
        const std::string ssidEsc = jsonEscape(WiFi.SSID().c_str());
        char ack[320];
        snprintf(ack, sizeof(ack),
                 "{\"type\":\"hello_ack\",\"device\":\"PocketAI-ESP32S3\",\"mac\":\"%s\",\"wifi_ssid\":\"%s\",\"proto\":1,\"sample_rate\":%lu,\"tts_sample_rate\":%lu,\"int_heap\":%lu}",
                 mac.c_str(),
                 ssidEsc.c_str(),
                 static_cast<unsigned long>(settings_.sampleRate),
                 static_cast<unsigned long>(settings_.ttsSampleRate),
                 static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
        enqueueOutbound(ack, false);
        Serial.printf("[PocketLink] Handshake OK | peer=\"%s\" (%s) | mac=%s | screenPIN=%s\n",
                      peerNameBuf_, app, mac.c_str(), sessionPin_);
        postEvent(CompanionEventType::CONNECTED, peerNameBuf_);
        postEvent(CompanionEventType::SHOW_PIN, sessionPin_);
    } else if (strcmp(type, "show_pin") == 0) {
        if (sessionPin_[0] == '\0') {
            snprintf(sessionPin_, sizeof(sessionPin_), "%06lu",
                     static_cast<unsigned long>(esp_random() % 1000000UL));
        }
        Serial.printf("[PocketLink] Displaying 6-digit screen PIN: %s\n", sessionPin_);
        postEvent(CompanionEventType::SHOW_PIN, sessionPin_);
    } else if (strcmp(type, "env_push") == 0) {
        std::string plaintext, matchedPin;
        const bool ok = decryptWithSessionOrFallback(
            getStr("salt", ""), getStr("iv", ""), getStr("data", ""), plaintext, matchedPin);

        std::string resp;
        if (!ok) {
            Serial.println("[PocketLink] env_push auth/decrypt failed (wrong PIN or tampered)");
            resp = "{\"type\":\"env_push_ack\",\"ok\":false,\"updated\":0,\"message\":\"配对码错误，请核对小智屏幕上的 6 位数字\"}";
        } else {
            bool wifiChanged = false;
            const int updated = RuntimeSecrets::instance().applyEnvJsonAndPersist(
                plaintext.data(), plaintext.size(), &wifiChanged);
            if (updated >= 0) {
                char buf[240];
                snprintf(buf, sizeof(buf),
                         "{\"type\":\"env_push_ack\",\"ok\":true,\"updated\":%d,\"wifi_changed\":%s,\"message\":\"已加密同步 %d 项配置到 NVS%s\"}",
                         updated, wifiChanged ? "true" : "false", updated,
                         wifiChanged ? "（正在切换新 Wi-Fi）" : "（已即时生效）");
                resp = buf;
                postEvent(CompanionEventType::SUBTITLE, "已收到手机加密 .env 配置");
                if (wifiChanged) {
                    postEvent(CompanionEventType::WIFI_RECONNECT, RuntimeSecrets::instance().wifiSsid);
                }
            } else {
                resp = "{\"type\":\"env_push_ack\",\"ok\":false,\"updated\":0,\"message\":\"配置 JSON 格式无效\"}";
            }
        }
        sendWsFrame(client, 0x01, reinterpret_cast<const uint8_t *>(resp.data()), resp.size());
    } else if (strcmp(type, "env_pull") == 0) {
        std::string challenge, matchedPin;
        const bool authOk = decryptWithSessionOrFallback(
            getStr("salt", ""), getStr("iv", ""), getStr("data", ""), challenge, matchedPin);

        std::string resp;
        if (!authOk) {
            Serial.println("[PocketLink] env_pull auth failed (wrong PIN)");
            resp = "{\"type\":\"env_pull_resp\",\"ok\":false,\"message\":\"配对码错误，请核对小智屏幕上的 6 位数字\"}";
        } else {
            const std::string mac = getMacLower();
            const std::string envJson = RuntimeSecrets::instance().exportEnvJson();
            std::string saltB64, ivB64, dataB64;
            if (RuntimeSecrets::encryptEnvPayload(matchedPin, mac, envJson, saltB64, ivB64, dataB64)) {
                resp.reserve(saltB64.size() + ivB64.size() + dataB64.size() + 128);
                resp = "{\"type\":\"env_pull_resp\",\"ok\":true,\"alg\":\"aes-256-gcm\",\"salt\":\"" +
                       saltB64 + "\",\"iv\":\"" + ivB64 + "\",\"data\":\"" + dataB64 + "\"}";
                Serial.printf("[PocketLink] Sent AES-256-GCM encrypted .env (%u B ct)\n",
                              static_cast<unsigned>(dataB64.size()));
            } else {
                resp = "{\"type\":\"env_pull_resp\",\"ok\":false,\"message\":\"ESP32 加密失败\"}";
            }
        }
        sendWsFrame(client, 0x01, reinterpret_cast<const uint8_t *>(resp.data()), resp.size());
    } else if (strcmp(type, "wifi_set") == 0) {
        std::string plaintext, matchedPin;
        const bool ok = decryptWithSessionOrFallback(
            getStr("salt", ""), getStr("iv", ""), getStr("data", ""), plaintext, matchedPin);

        std::string resp;
        if (!ok) {
            Serial.println("[PocketLink] wifi_set auth/decrypt failed (wrong PIN)");
            resp = "{\"type\":\"wifi_set_ack\",\"ok\":false,\"message\":\"配对码错误，请核对小智屏幕上的 6 位数字\"}";
            sendWsFrame(client, 0x01, reinterpret_cast<const uint8_t *>(resp.data()), resp.size());
        } else {
            bool wifiChanged = false;
            const int updated = RuntimeSecrets::instance().applyEnvJsonAndPersist(
                plaintext.data(), plaintext.size(), &wifiChanged);
            const std::string newSsid = RuntimeSecrets::instance().wifiSsid;
            if (updated > 0 && !newSsid.empty()) {
                char buf[240];
                snprintf(buf, sizeof(buf),
                         "{\"type\":\"wifi_set_ack\",\"ok\":true,\"ssid\":\"%s\",\"message\":\"已加密保存 Wi-Fi（%s），正在切换连接\"}",
                         jsonEscape(newSsid.c_str()).c_str(), jsonEscape(newSsid.c_str()).c_str());
                resp = buf;
                sendWsFrame(client, 0x01, reinterpret_cast<const uint8_t *>(resp.data()), resp.size());
                postEvent(CompanionEventType::WIFI_RECONNECT, newSsid);
            } else {
                resp = "{\"type\":\"wifi_set_ack\",\"ok\":false,\"message\":\"Wi-Fi 名称不能为空\"}";
                sendWsFrame(client, 0x01, reinterpret_cast<const uint8_t *>(resp.data()), resp.size());
            }
        }
    } else if (strcmp(type, "ping") == 0) {
        const cJSON *tsItem = cJSON_GetObjectItemCaseSensitive(root, "ts");
        const long long ts = (tsItem && cJSON_IsNumber(tsItem)) ? static_cast<long long>(tsItem->valuedouble) : 0;
        char pong[96];
        snprintf(pong, sizeof(pong), "{\"type\":\"pong\",\"ts\":%lld}", ts);
        enqueueOutbound(pong, false);
    } else if (strcmp(type, "state") == 0) {
        FaceMode face = parseFaceMode(getStr("face", "neutral"));
        postEvent(CompanionEventType::STATE, getStr("status", ""), face);
    } else if (strcmp(type, "subtitle") == 0) {
        const cJSON *clr = cJSON_GetObjectItemCaseSensitive(root, "clear");
        const bool isClear = (clr && cJSON_IsTrue(clr));
        postEvent(CompanionEventType::SUBTITLE, getStr("text", ""), FaceMode::NEUTRAL, 0, isClear);
    } else if (strcmp(type, "tool_status") == 0) {
        const char *summary = getStr("summary", "");
        const char *tool = getStr("tool", "");
        postEvent(CompanionEventType::TOOL_STATUS, summary[0] ? summary : tool, FaceMode::THINKING);
    } else if (strcmp(type, "tts_start") == 0) {
        const cJSON *srItem = cJSON_GetObjectItemCaseSensitive(root, "sample_rate");
        uint32_t sr = (srItem && cJSON_IsNumber(srItem) && srItem->valueint >= 8000 && srItem->valueint <= 48000)
                          ? static_cast<uint32_t>(srItem->valueint)
                          : 16000;
        clearDownlink();
        playbackAbort_ = false;
        ttsTargetSampleRate_ = sr;
        ttsEndReceived_ = false;
        ttsStreamOpen_ = true;
        if (audioOut_) {
            audioOut_->clearStop();
        }
        postEvent(CompanionEventType::TTS_START, getStr("text", ""), FaceMode::SPEAKING, sr);
    } else if (strcmp(type, "text_delta") == 0) {
        postEvent(CompanionEventType::TEXT_DELTA, getStr("text", ""), FaceMode::SPEAKING);
    } else if (strcmp(type, "tts_end") == 0) {
        ttsEndReceived_ = true;
        FaceMode face = parseFaceMode(getStr("face", "happy"), FaceMode::HAPPY);
        const cJSON *keep = cJSON_GetObjectItemCaseSensitive(root, "keep_turn");
        const bool keepTurn = (keep && cJSON_IsTrue(keep));
        postEvent(CompanionEventType::TTS_END, getStr("status", ""), face, 0, keepTurn);
    } else if (strcmp(type, "img_start") == 0) {
        const cJSON *wItem = cJSON_GetObjectItemCaseSensitive(root, "width");
        const cJSON *hItem = cJSON_GetObjectItemCaseSensitive(root, "height");
        const int w = (wItem && cJSON_IsNumber(wItem)) ? wItem->valueint : 160;
        const int h = (hItem && cJSON_IsNumber(hItem)) ? hItem->valueint : 160;
        const size_t need = (w > 0 && h > 0) ? (static_cast<size_t>(w) * static_cast<size_t>(h) * 2U) : 0;
        if (imgBuf_ && w > 0 && w <= 200 && h > 0 && h <= 200 && need <= ARTWORK_MAX_BYTES) {
            imgWidth_ = w;
            imgHeight_ = h;
            imgExpectedBytes_ = need;
            imgReceivedBytes_ = 0;
            strncpy(imgCaption_, getStr("caption", ""), sizeof(imgCaption_) - 1);
            imgCaption_[sizeof(imgCaption_) - 1] = '\0';
            Serial.printf("[PocketLink] Receiving RGB565 artwork %dx%d (%u B)\n",
                          w, h, static_cast<unsigned>(need));
        } else {
            imgExpectedBytes_ = 0;
            imgReceivedBytes_ = 0;
        }
    } else if (strcmp(type, "img_end") == 0) {
        if (imgBuf_ && imgExpectedBytes_ > 0 && imgReceivedBytes_ >= imgExpectedBytes_) {
            postEvent(CompanionEventType::ARTWORK_READY, imgCaption_);
        }
    } else if (strcmp(type, "tts_cancel") == 0) {
        stopPlayback();
        postEvent(CompanionEventType::TTS_CANCEL);
    } else if (strcmp(type, "error") == 0) {
        const cJSON *spk = cJSON_GetObjectItemCaseSensitive(root, "speak");
        const bool speak = (spk && cJSON_IsTrue(spk));
        postEvent(CompanionEventType::ERROR_MSG, getStr("message", "手机端处理失败"), FaceMode::SAD, 0, speak);
    }

    cJSON_Delete(root);
}

void CompanionLink::handleBinaryMessage(const uint8_t *data, size_t len) {
    if (!data || len <= 4) return;
    const uint8_t streamType = data[0];
    const uint8_t flags = data[1];
    if (streamType == 0x02 && ttsStreamOpen_ && !playbackAbort_) {
        const uint8_t *pcm = data + 4;
        size_t pcmBytes = (len - 4) & ~static_cast<size_t>(1);
        size_t written = 0;
        uint32_t waitStart = millis();
        while (written < pcmBytes && !playbackAbort_ && connected_) {
            const size_t n = writeDownlink(pcm + written, pcmBytes - written);
            written += n;
            if (written < pcmBytes) {
                if (millis() - waitStart > 1500) break;
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }
        if ((flags & 0x01u) != 0) {
            ttsEndReceived_ = true;
        }
    } else if (streamType == 0x03 && imgBuf_ && imgExpectedBytes_ > 0) {
        const uint8_t *pixels = data + 4;
        const size_t chunkLen = len - 4;
        const size_t remain = (imgReceivedBytes_ < imgExpectedBytes_)
                                  ? (imgExpectedBytes_ - imgReceivedBytes_)
                                  : 0;
        const size_t toCopy = (chunkLen <= remain) ? chunkLen : remain;
        if (toCopy > 0) {
            memcpy(imgBuf_ + imgReceivedBytes_, pixels, toCopy);
            imgReceivedBytes_ += toCopy;
        }
        if (((flags & 0x01u) != 0) && imgReceivedBytes_ >= imgExpectedBytes_) {
            postEvent(CompanionEventType::ARTWORK_READY, imgCaption_);
        }
    }
}

void CompanionLink::wsTaskEntry(void *arg) {
    static_cast<CompanionLink *>(arg)->runWsLoop();
}

void CompanionLink::runWsLoop() {
    WiFiServer server(settings_.companionWsPort);
    bool serverStarted = false;
    NetworkClient client;

    uint8_t uplinkFrameBuf[4 + 2048];

    while (true) {
        if (WiFi.status() != WL_CONNECTED) {
            if (servicesReady_) {
                MDNS.end();
                servicesReady_ = false;
            }
            if (connected_) {
                client.stop();
                connected_ = false;
                handshakeDone_ = false;
                uplinkStreaming_ = false;
                stopPlayback();
                postEvent(CompanionEventType::DISCONNECTED);
            }
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }

        if (!serverStarted) {
            server.begin();
            serverStarted = true;
            Serial.printf("[PocketLink] WebSocket server listening on ws://%s:%u/ws\n",
                          WiFi.localIP().toString().c_str(), settings_.companionWsPort);
        }
        ensureNetworkServices();

        // Accept new client (replaces stale client seamlessly)
        NetworkClient incoming = server.accept();
        if (incoming) {
            incoming.setNoDelay(true);
            Serial.printf("[PocketLink] Incoming connection from %s\n",
                          incoming.remoteIP().toString().c_str());
            if (performWsHandshake(incoming)) {
                if (connected_) {
                    client.stop();
                    postEvent(CompanionEventType::DISCONNECTED);
                }
                client = incoming;
                connected_ = true;
                handshakeDone_ = false;
                peerNameBuf_[0] = '\0';
                uplinkStreaming_ = false;
                clearUplink();
                clearDownlink();
                OutboundMsg dump;
                while (xQueueReceive(outQueue_, &dump, 0) == pdTRUE) {}
                lastActivityMs_ = millis();
                Serial.println("[PocketLink] WebSocket upgraded (101)");
            } else {
                incoming.stop();
            }
        }

        if (!connected_) {
            const uint32_t now = millis();
            if (now - lastBeaconMs_ >= 2000) {
                lastBeaconMs_ = now;
                sendDiscoveryBeacon();
            }
            vTaskDelay(pdMS_TO_TICKS(25));
            continue;
        }

        if (!client.connected()) {
            Serial.println("[PocketLink] Phone disconnected");
            client.stop();
            connected_ = false;
            handshakeDone_ = false;
            uplinkStreaming_ = false;
            stopPlayback();
            postEvent(CompanionEventType::DISCONNECTED);
            continue;
        }

        // 1) Process incoming frames (non-blocking check)
        bool alive = true;
        int rxCount = 0;
        while (client.available() > 0 && rxCount < 8) {
            if (!readWsFrame(client)) {
                alive = false;
                break;
            }
            ++rxCount;
        }
        if (!alive) {
            Serial.println("[PocketLink] Session closed by peer");
            client.stop();
            connected_ = false;
            handshakeDone_ = false;
            uplinkStreaming_ = false;
            stopPlayback();
            postEvent(CompanionEventType::DISCONNECTED);
            continue;
        }

        // 2) Flush mic uplink audio frames (1024..2048 B chunks = 32..64 ms @ 16 kHz)
        auto flushUplink = [&](bool flushAll) -> bool {
            while (true) {
                const size_t minChunk = flushAll ? 2 : 1024;
                portENTER_CRITICAL(&ringMux_);
                const size_t avail = ringAvailable(upHead_, upTail_, UPLINK_RING_BYTES);
                portEXIT_CRITICAL(&ringMux_);
                if (avail < minChunk) break;
                const size_t n = readUplink(uplinkFrameBuf + 4, 2048);
                if (n == 0) break;
                uplinkFrameBuf[0] = 0x01;  // Mic uplink
                uplinkFrameBuf[1] = 0x00;
                uplinkFrameBuf[2] = static_cast<uint8_t>(uplinkSeq_ & 0xFFu);
                uplinkFrameBuf[3] = static_cast<uint8_t>((uplinkSeq_ >> 8) & 0xFFu);
                ++uplinkSeq_;
                if (!sendWsFrame(client, 0x02, uplinkFrameBuf, 4 + n)) {
                    return false;
                }
            }
            return true;
        };

        if (!flushUplink(false)) {
            client.stop();
            connected_ = false;
            handshakeDone_ = false;
            uplinkStreaming_ = false;
            stopPlayback();
            postEvent(CompanionEventType::DISCONNECTED);
            continue;
        }

        // 3) Drain outbound JSON control messages
        OutboundMsg msg;
        while (xQueueReceive(outQueue_, &msg, 0) == pdTRUE) {
            if (msg.flushUplinkFirst) {
                if (!flushUplink(true)) {
                    alive = false;
                    break;
                }
            }
            if (!sendWsFrame(client, 0x01,
                             reinterpret_cast<const uint8_t *>(msg.json), strlen(msg.json))) {
                alive = false;
                break;
            }
        }
        if (!alive) {
            client.stop();
            connected_ = false;
            handshakeDone_ = false;
            uplinkStreaming_ = false;
            stopPlayback();
            postEvent(CompanionEventType::DISCONNECTED);
            continue;
        }

        // Idle watchdog: if completely silent for >45 s, send a WS ping
        const uint32_t now = millis();
        if (now - lastActivityMs_ > 45000) {
            lastActivityMs_ = now;
            if (!sendWsFrame(client, 0x09, nullptr, 0)) {
                client.stop();
                connected_ = false;
                handshakeDone_ = false;
                uplinkStreaming_ = false;
                stopPlayback();
                postEvent(CompanionEventType::DISCONNECTED);
                continue;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void CompanionLink::spkTaskEntry(void *arg) {
    static_cast<CompanionLink *>(arg)->runSpkLoop();
}

void CompanionLink::runSpkLoop() {
    int16_t pcmBuf[512];
    uint32_t configuredSr = 0;
    bool prebuffered = false;
    bool fadeInPending = false;

    while (true) {
        if (!ttsStreamOpen_ || !audioOut_ || !audioOut_->isReady()) {
            if (spkActive_) {
                spkActive_ = false;
            }
            prebuffered = false;
            fadeInPending = false;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (playbackAbort_) {
            clearDownlink();
            ttsStreamOpen_ = false;
            ttsEndReceived_ = false;
            prebuffered = false;
            fadeInPending = false;
            if (spkActive_) {
                audioOut_->writeSilenceMs(20);
                spkActive_ = false;
            }
            continue;
        }

        const uint32_t wantSr = ttsTargetSampleRate_;
        if (wantSr != configuredSr && wantSr >= 8000 && wantSr <= 48000) {
            audioOut_->setSampleRate(wantSr);
            configuredSr = wantSr;
        }

        // Pre-buffer ~160 ms of PCM before feeding I2S so Wi-Fi jitter never causes DMA underrun clicks
        if (!prebuffered) {
            const size_t targetBytes = (wantSr * sizeof(int16_t) * 160U) / 1000U;
            portENTER_CRITICAL(&ringMux_);
            const size_t avail = ringAvailable(downHead_, downTail_, DOWNLINK_RING_BYTES);
            portEXIT_CRITICAL(&ringMux_);
            if (avail < targetBytes && !ttsEndReceived_) {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            prebuffered = true;
            fadeInPending = true;
        }

        const size_t bytesRead = readDownlink(reinterpret_cast<uint8_t *>(pcmBuf), sizeof(pcmBuf));
        if (bytesRead >= 2) {
            const size_t samples = bytesRead / sizeof(int16_t);
            if (fadeInPending) {
                const size_t fadeN = (samples < 80) ? samples : 80;
                for (size_t i = 0; i < fadeN; ++i) {
                    pcmBuf[i] = static_cast<int16_t>((static_cast<int32_t>(pcmBuf[i]) * static_cast<int32_t>(i)) /
                                                     static_cast<int32_t>(fadeN));
                }
                fadeInPending = false;
            }
            spkActive_ = true;
            audioOut_->writePcm16(pcmBuf, samples, 300);
        } else if (ttsEndReceived_) {
            // Drain DMA tail cleanly with short silence, then mark TTS complete
            if (spkActive_) {
                audioOut_->writeSilenceMs(60);
            }
            spkActive_ = false;
            ttsStreamOpen_ = false;
            ttsEndReceived_ = false;
            prebuffered = false;
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}
