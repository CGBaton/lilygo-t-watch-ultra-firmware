#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

// =============================================================================
// CGB ESP-LINK Universal Bidirectional ESP-NOW Protocol (v1)
// Zero-dependency portable header for ESP32, ESP32-S3, ESP32-C3, and ESP8266.
// All packets fit well within ESP-NOW v1 250-byte limit (max packet <= 76 B).
// Channel: Fixed Channel 1 (CGB_ESP_CHANNEL = 1).
// =============================================================================

static constexpr uint8_t CGB_ESP_CHANNEL     = 1;
static constexpr uint8_t CGB_ESP_PROTO_VER   = 1;
static constexpr uint8_t CGB_ESP_MAX_WIDGETS = 16;
static constexpr char    CGB_ESP_MAGIC[4]    = {'C', 'G', 'E', '1'};
static constexpr uint8_t CGB_ESP_BCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

enum CgbEspPktType : uint8_t {
    ESP_PKT_WATCH_SCAN = 1,  // Watch  -> Broadcast
    ESP_PKT_DEV_HELLO  = 2,  // Device -> Broadcast or Watch MAC
    ESP_PKT_CONNECT    = 3,  // Watch  -> Device MAC
    ESP_PKT_UI_CLEAR   = 4,  // Device -> Watch
    ESP_PKT_UI_WIDGET  = 5,  // Device -> Watch
    ESP_PKT_UI_COMMIT  = 6,  // Device -> Watch
    ESP_PKT_CTRL_EVENT = 7,  // Watch  -> Device
    ESP_PKT_UI_STATE   = 8,  // Device -> Watch (lightweight widget state update)
    ESP_PKT_WATCH_CMD  = 9,  // Device -> Watch (bidirectional watch control)
    ESP_PKT_WATCH_INFO = 10, // Watch  -> Device (battery, theme, RTC telemetry)
    ESP_PKT_HEARTBEAT  = 11, // Bidirectional keepalive
    ESP_PKT_BYE        = 12  // Bidirectional clean disconnect / exit
};

enum CgbEspWidgetType : uint8_t {
    W_BUTTON = 1, // Momentary press / release / click button
    W_TOGGLE = 2, // ON / OFF switch (value: 0 or 1)
    W_SLIDER = 3, // Integer slider (minVal..maxVal, step, value)
    W_VALUE  = 4, // Read-only telemetry / sensor card (label + text)
    W_DPAD   = 5, // 4-way + center pad (0=CENTER/STOP, 1=UP, 2=DOWN, 3=LEFT, 4=RIGHT)
    W_INPUT  = 6  // Tap opens 4-page UTF-8 keyboard -> sends EV_TEXT
};

enum CgbEspWidgetFlags : uint8_t {
    WFLAG_NONE       = 0x00,
    WFLAG_HALF_WIDTH = 0x01, // Pair two adjacent widgets side-by-side
    WFLAG_ACCENT     = 0x02, // Highlight with primary theme accent
    WFLAG_DISABLED   = 0x04, // Dimmed read-only state
    WFLAG_CIRCLE     = 0x08, // Render W_BUTTON / W_TOGGLE as a centered circular button
    WFLAG_COLOR      = 0x10  // Interpret (uint16_t)minVal as RGB565 color (W_BUTTON / W_TOGGLE)
};

enum CgbEspDevFlags : uint8_t {
    DEV_FLAG_NONE        = 0x00,
    DEV_FLAG_REQ_CONNECT = 0x01 // Device actively pings watch (shows REQ badge)
};

enum CgbEspDevCaps : uint8_t {
    DEV_CAP_NONE      = 0x00,
    DEV_CAP_WATCH_CMD = 0x01 // Device may send ESP_PKT_WATCH_CMD
};

enum CgbEspEventType : uint8_t {
    EV_CLICK   = 1, // Button tap completed
    EV_PRESS   = 2, // Button pressed down
    EV_RELEASE = 3, // Button released
    EV_CHANGE  = 4, // Toggle (0/1) or Slider value changed
    EV_TEXT    = 5, // Input UTF-8 string submitted in text[48]
    EV_DPAD    = 6  // D-Pad direction (value: 0=CENTER/STOP, 1=UP, 2=DOWN, 3=LEFT, 4=RIGHT)
};

enum CgbEspDpadDir : int16_t {
    DPAD_STOP   = 0,
    DPAD_CENTER = 0,
    DPAD_UP     = 1,
    DPAD_DOWN   = 2,
    DPAD_LEFT   = 3,
    DPAD_RIGHT  = 4
};

enum CgbEspStateMask : uint8_t {
    STATE_UPD_VALUE = 0x01,
    STATE_UPD_TEXT  = 0x02,
    STATE_UPD_FLAGS = 0x04
};

enum CgbEspWatchCmd : uint8_t {
    WCMD_TOAST      = 1, // Display UTF-8 banner text[64] for param ms (0 -> 3000 ms)
    WCMD_VIBRATE    = 2, // DRV2605 haptic effect param (1..123, 0 -> 47)
    WCMD_BRIGHTNESS = 3, // Display brightness 15..255
    WCMD_TORCH      = 4, // param=1 white screen overlay ON, 0 OFF
    WCMD_WAKE       = 5, // Wake display / reset auto-sleep timer
    WCMD_THEME      = 6, // Switch CGB theme 0..6
    WCMD_GET_INFO   = 7, // Watch replies immediately with ESP_PKT_WATCH_INFO
    WCMD_DISCONNECT = 8  // Device ends session cleanly
};

struct __attribute__((packed)) CgbEspHeader {
    char     magic[4]; // {'C','G','E','1'}
    uint8_t  ver;      // CGB_ESP_PROTO_VER (1)
    uint8_t  type;     // CgbEspPktType
    uint16_t seq;      // Monotonic packet sequence number
};

struct __attribute__((packed)) CgbEspWatchScanPkt {
    CgbEspHeader hdr;
    char         watchName[16]; // Null-terminated UTF-8 watch name
    int8_t       batteryPct;    // 0..100, or -1 if unknown
    uint8_t      flags;         // Reserved (0)
};

struct __attribute__((packed)) CgbEspDevHelloPkt {
    CgbEspHeader hdr;
    uint8_t      flags;        // CgbEspDevFlags (bit0 = DEV_FLAG_REQ_CONNECT)
    uint8_t      caps;         // CgbEspDevCaps  (bit0 = DEV_CAP_WATCH_CMD)
    uint8_t      widgetCount;  // 0..CGB_ESP_MAX_WIDGETS
    uint8_t      reserved;
    char         devName[24];  // Null-terminated UTF-8 device name
    char         devDesc[24];  // Null-terminated UTF-8 short description
};

struct __attribute__((packed)) CgbEspConnectPkt {
    CgbEspHeader hdr;
    char         watchName[16];
    uint8_t      flags;        // Reserved (0)
};

struct __attribute__((packed)) CgbEspUiClearPkt {
    CgbEspHeader hdr;
    uint8_t      totalWidgets; // Expected widget count
};

struct __attribute__((packed)) CgbEspUiWidgetPkt {
    CgbEspHeader hdr;
    uint8_t      id;           // 0..15
    uint8_t      type;         // CgbEspWidgetType
    uint8_t      flags;        // CgbEspWidgetFlags
    uint8_t      reserved;
    int16_t      minVal;       // Slider min, or RGB565 color when WFLAG_COLOR set on button/toggle
    int16_t      maxVal;       // Slider max
    int16_t      step;         // Slider step (>= 1)
    int16_t      value;        // Current value (toggle 0/1, slider val, etc.)
    char         label[24];    // Null-terminated UTF-8 label
    char         text[32];     // Null-terminated UTF-8 value/unit or input text
};

struct __attribute__((packed)) CgbEspUiCommitPkt {
    CgbEspHeader hdr;
    uint8_t      widgetCount;
};

struct __attribute__((packed)) CgbEspCtrlEventPkt {
    CgbEspHeader hdr;
    uint8_t      widgetId;     // Target widget id
    uint8_t      event;        // CgbEspEventType
    int16_t      value;        // Toggle 0/1, slider val, or D-pad dir 0..4
    char         text[48];     // UTF-8 string for EV_TEXT
};

struct __attribute__((packed)) CgbEspUiStatePkt {
    CgbEspHeader hdr;
    uint8_t      widgetId;
    uint8_t      flags;        // New flags (when STATE_UPD_FLAGS set)
    uint8_t      mask;         // CgbEspStateMask (0 -> VALUE | TEXT)
    int16_t      value;
    char         text[32];
};

struct __attribute__((packed)) CgbEspWatchCmdPkt {
    CgbEspHeader hdr;
    uint8_t      cmd;          // CgbEspWatchCmd
    uint8_t      reserved;
    int16_t      param;        // Duration ms / haptic effect / brightness / theme / on-off
    char         text[64];     // UTF-8 toast text
};

struct __attribute__((packed)) CgbEspWatchInfoPkt {
    CgbEspHeader hdr;
    int8_t       batteryPct;   // 0..100 or -1
    uint8_t      charging;     // 0 or 1
    uint8_t      brightness;   // 15..255
    uint8_t      theme;        // 0..6
    uint16_t     year;
    uint8_t      month;
    uint8_t      day;
    uint8_t      hour;
    uint8_t      minute;
    uint8_t      second;
    uint8_t      reserved;
};

struct __attribute__((packed)) CgbEspHeartbeatPkt {
    CgbEspHeader hdr;
    uint8_t      role;         // 1 = Watch, 2 = Device
    uint8_t      flags;
};

struct __attribute__((packed)) CgbEspByePkt {
    CgbEspHeader hdr;
    uint8_t      reason;       // 0 = Normal disconnect / app closed
};

// Unified tagged envelope (handy for fixed-size queues and sizeof checks)
union __attribute__((packed)) CgbEspPacket {
    CgbEspHeader       hdr;
    CgbEspWatchScanPkt scan;
    CgbEspDevHelloPkt  hello;
    CgbEspConnectPkt   connect;
    CgbEspUiClearPkt   uiClear;
    CgbEspUiWidgetPkt  uiWidget;
    CgbEspUiCommitPkt  uiCommit;
    CgbEspCtrlEventPkt ctrlEvent;
    CgbEspUiStatePkt   uiState;
    CgbEspWatchCmdPkt  watchCmd;
    CgbEspWatchInfoPkt watchInfo;
    CgbEspHeartbeatPkt heartbeat;
    CgbEspByePkt       bye;
};

static_assert(sizeof(CgbEspPacket) == 76, "CgbEspPacket must remain 76 bytes for wire compatibility");
static_assert(sizeof(CgbEspPacket) <= 220, "CgbEspPacket exceeds 220-byte budget");
static_assert(sizeof(CgbEspPacket) <= 250, "CgbEspPacket exceeds ESP-NOW v1 250-byte limit");

static inline void cgbEspInitHeader(CgbEspHeader &hdr, CgbEspPktType type, uint16_t seq) {
    memcpy(hdr.magic, CGB_ESP_MAGIC, 4);
    hdr.ver  = CGB_ESP_PROTO_VER;
    hdr.type = static_cast<uint8_t>(type);
    hdr.seq  = seq;
}

static inline void cgbEspCopyStr(char *dst, size_t dstCap, const char *src) {
    if (!dst || dstCap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dstCap) n = dstCap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static inline size_t cgbEspMinSizeForType(uint8_t type) {
    switch (type) {
        case ESP_PKT_WATCH_SCAN: return sizeof(CgbEspWatchScanPkt);
        case ESP_PKT_DEV_HELLO:  return sizeof(CgbEspDevHelloPkt);
        case ESP_PKT_CONNECT:    return sizeof(CgbEspConnectPkt);
        case ESP_PKT_UI_CLEAR:   return sizeof(CgbEspUiClearPkt);
        case ESP_PKT_UI_WIDGET:  return sizeof(CgbEspUiWidgetPkt);
        case ESP_PKT_UI_COMMIT:  return sizeof(CgbEspUiCommitPkt);
        case ESP_PKT_CTRL_EVENT: return sizeof(CgbEspCtrlEventPkt);
        case ESP_PKT_UI_STATE:   return sizeof(CgbEspUiStatePkt);
        case ESP_PKT_WATCH_CMD:  return sizeof(CgbEspWatchCmdPkt);
        case ESP_PKT_WATCH_INFO: return sizeof(CgbEspWatchInfoPkt);
        case ESP_PKT_HEARTBEAT:  return sizeof(CgbEspHeartbeatPkt);
        case ESP_PKT_BYE:        return sizeof(CgbEspByePkt);
        default:                 return 0;
    }
}

static inline bool cgbEspValidatePacket(const uint8_t *data, int len) {
    if (!data || len < static_cast<int>(sizeof(CgbEspHeader))) return false;
    if (len > static_cast<int>(sizeof(CgbEspPacket))) return false;
    if (memcmp(data, CGB_ESP_MAGIC, 4) != 0) return false;
    const CgbEspHeader *h = reinterpret_cast<const CgbEspHeader *>(data);
    if (h->ver != CGB_ESP_PROTO_VER) return false;
    size_t minSz = cgbEspMinSizeForType(h->type);
    return (minSz > 0 && static_cast<size_t>(len) >= minSz);
}
