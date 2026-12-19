#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"
#include "CgbChatProto.h"

#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stdint.h>

class ChatApp {
public:
    static constexpr int MAX_PEERS          = 12;
    static constexpr int MAX_MSGS_PER_ROOM  = 16;
    static constexpr int RX_QUEUE_SIZE      = 16;

    void onEnter(HardwareManager &hw);
    void onExit(HardwareManager &hw);
    bool update(HardwareManager &hw);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw);
    void render(Canvas &c, const ColorTheme &theme);

    // Serial diagnostic self-test (`CHATTEST`)
    void runSelfTest();
    bool isRadioActive() const { return _radioActive; }
    void setRadioAllowed(bool allowed) { _radioAllowed = allowed; }

private:
    enum class View : uint8_t {
        PEERS = 0,
        ROOM,
        KEYBOARD
    };

    enum class ListTab : uint8_t {
        NEARBY = 0, // Live ONLINE peers only (both have CHAT open)
        SAVED       // Peers with saved history (readable even when offline)
    };

    enum class KbPurpose : uint8_t {
        MESSAGE = 0,
        NICKNAME
    };

    enum class KbPage : uint8_t {
        RU = 0,
        LOWER,
        UPPER,
        SYM
    };

    struct ChatMsg {
        bool     fromMe;
        bool     acked;
        uint16_t seq;
        uint8_t  hour;
        uint8_t  minute;
        char     sender[16];
        char     text[181];
    };

    struct RoomThread {
        ChatMsg msgs[MAX_MSGS_PER_ROOM];
        int     count;
    };

    struct PeerInfo {
        uint8_t  mac[6];
        char     nick[16];
        uint32_t lastSeenMs;
        bool     online;       // true ONLY if heartbeat/msg received within 8s and no PKT_BYE
        uint16_t unread;
        uint16_t lastRxSeq;
        bool     hasLastRxSeq;
    };

    struct RxItem {
        uint8_t       mac[6];
        CgbChatPacket pkt;
    };

    struct __attribute__((packed)) SavedRoomHeader {
        char     magic[4]; // "CGR1"
        uint8_t  isAllChat;
        uint8_t  mac[6];
        char     nick[16];
        uint16_t msgCount;
    };

    // Transport / NVS helpers
    void loadNickname();
    void saveNickname(const char *nick);
    bool startEspNow();
    void stopEspNow();
    bool ensureUnicastPeer(const uint8_t mac[6]);
    bool sendPacket(const uint8_t destMac[6], const CgbChatPacket &pkt);
    void sendBeaconReq();
    void broadcastBye();
    void startDiscoveryBurst();

    // LittleFS persistence (/cgb_chat/)
    bool ensureChatFs();
    void loadAllSavedFromFs();
    bool saveRoomToFs(int peerIdx);
    void removeRoomFromFs(int peerIdx);
    static void formatRoomPath(char *out, size_t outLen, int peerIdx, const uint8_t *mac);

    // Peer & thread state helpers
    void ensureThreadsAllocated();
    int  findPeerByMac(const uint8_t mac[6]) const;
    int  upsertPeer(const uint8_t mac[6], const char *nick, uint32_t nowMs, bool markOnline);
    RoomThread *roomForIndex(int peerIdx); // -1 = ALL CHAT, 0..MAX_PEERS-1 = peer
    void appendMessage(int peerIdx, bool fromMe, uint16_t seq, const char *sender,
                       const char *text, const WatchTime &wt, bool persist = true);
    void markAcked(int peerIdx, uint16_t seq);
    void sendChatText(const char *text, HardwareManager &hw);
    void processRxItem(const RxItem &item, HardwareManager &hw);
    void openRoom(int peerIdx);

    // Filtered list helpers (returns entry count; entry -1 = ALL CHAT, >=0 = peer index)
    int  buildVisibleEntries(int *outEntries, int maxEntries) const;
    int  countOnlinePeers() const;
    int  countSavedRooms() const;
    int  findResumePeerIdx() const;

    // UTF-8 helpers
    static void utf8PopBack(char *buf, size_t &len);
    static void utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str);

    // Touch handlers
    bool handlePeersTouch(const TouchEvent &ev);
    bool handleRoomTouch(const TouchEvent &ev, HardwareManager &hw);
    bool handleKeyboardTouch(const TouchEvent &ev, HardwareManager &hw);

    // Rendering
    void renderTopBar(Canvas &c, const ColorTheme &theme,
                      const char *title, const char *rightLabel, bool rightBtn);
    void renderPeers(Canvas &c, const ColorTheme &theme);
    void renderRoom(Canvas &c, const ColorTheme &theme);
    void renderKeyboard(Canvas &c, const ColorTheme &theme);

    // ESP-NOW static callback trampoline (Wi-Fi task context)
    static void onEspNowRecvRaw(const uint8_t *mac, const uint8_t *data, int len);
    void enqueueRxFromTask(const uint8_t *mac, const uint8_t *data, int len);

    // Runtime state
    bool     _radioActive       = false;
    bool     _radioAllowed      = true; // PROCESSES ESP-NOW toggle
    bool     _dirty             = true;
    bool     _fsLoaded          = false;
    View     _view              = View::PEERS;
    ListTab  _tab               = ListTab::NEARBY;
    char     _myNick[16]        = {};
    uint8_t  _myMac[6]          = {};
    uint16_t _txSeq             = 0;

    // Presence heartbeat & rapid scan burst
    bool     _scanning          = false;
    uint32_t _scanEndMs         = 0;
    uint32_t _lastBeaconMs      = 0;
    uint32_t _lastPresenceCheck = 0;

    // Peers & rooms (-1 = ALL CHAT broadcast room, 0.._peerCount-1 = 1-on-1 peer)
    PeerInfo    _peers[MAX_PEERS] = {};
    int         _peerCount        = 0;
    int         _peerPage         = 0;
    int         _activePeerIdx    = -1;
    int         _allChatUnread    = 0;
    int         _roomScrollOffset = 0;

    // Last active conversation for 1-tap RESUME across app switches (e.g. CHAT -> CALC -> CHAT)
    bool        _hasResumeRoom    = false;
    bool        _resumeIsAll      = false;
    uint8_t     _resumeMac[6]     = {};
    char        _resumeNick[16]   = {};

    // Threads allocated in PSRAM (index 0 = ALL CHAT, index 1..MAX_PEERS = peers)
    RoomThread *_threads          = nullptr;

    // UTF-8 keyboard state
    KbPurpose _kbPurpose     = KbPurpose::MESSAGE;
    KbPage    _kbPage        = KbPage::RU;
    char      _draft[181]    = {};
    size_t    _draftLen      = 0;

    // Thread-safe RX ring buffer
    portMUX_TYPE _rxMux      = portMUX_INITIALIZER_UNLOCKED;
    RxItem       _rxQueue[RX_QUEUE_SIZE] = {};
    volatile int _rxHead     = 0;
    volatile int _rxTail     = 0;

    static ChatApp *s_active;
};
