#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

// Portable CGB ESP-NOW Watch-to-Watch Wire Protocol (v1)
// 100% wire-compatible with lilygo_twatch_ultra_cgb (sizeof == 204 bytes, Channel 1).

static constexpr uint8_t CGB_CHAT_CHANNEL = 1;
static constexpr char    CGB_CHAT_MAGIC[4] = {'C', 'G', 'B', '1'};
static constexpr uint8_t CGB_CHAT_BCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

enum CgbChatPktType : uint8_t {
    PKT_BEACON_REQ = 1,
    PKT_BEACON_RSP = 2,
    PKT_CHAT_MSG   = 3,
    PKT_CHAT_ACK   = 4,
    PKT_BYE        = 5
};

struct __attribute__((packed)) CgbChatPacket {
    char     magic[4];   // {'C','G','B','1'}
    uint8_t  type;       // CgbChatPktType
    uint16_t seq;        // message sequence number
    char     nick[16];   // null-terminated UTF-8 sender nickname
    uint8_t  textLen;    // valid UTF-8 byte length in text[] (0..180)
    char     text[180];  // UTF-8 message payload (Russian Cyrillic + Latin)
};

static_assert(sizeof(CgbChatPacket) == 204, "CgbChatPacket must be exactly 204 bytes");
static_assert(sizeof(CgbChatPacket) <= 250, "CgbChatPacket exceeds ESP-NOW v1 250-byte limit");

static inline void cgbChatInitPacket(CgbChatPacket &pkt,
                                     CgbChatPktType type,
                                     uint16_t seq,
                                     const char *nick,
                                     const char *text = nullptr) {
    memset(&pkt, 0, sizeof(pkt));
    memcpy(pkt.magic, CGB_CHAT_MAGIC, 4);
    pkt.type = static_cast<uint8_t>(type);
    pkt.seq  = seq;

    if (nick && nick[0]) {
        strncpy(pkt.nick, nick, sizeof(pkt.nick) - 1);
        pkt.nick[sizeof(pkt.nick) - 1] = '\0';
    }
    if (text && text[0]) {
        size_t len = strlen(text);
        if (len > sizeof(pkt.text) - 1) len = sizeof(pkt.text) - 1;
        memcpy(pkt.text, text, len);
        pkt.text[len] = '\0';
        pkt.textLen = static_cast<uint8_t>(len);
    }
}

static inline bool cgbChatValidatePacket(const uint8_t *data, int len) {
    if (!data || len != static_cast<int>(sizeof(CgbChatPacket))) return false;
    return memcmp(data, CGB_CHAT_MAGIC, 4) == 0;
}
