#pragma once

#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"
#include "../../gfx/Canvas.h"
#include "CgbChatProto.h"

class ChatApp {
public:
    ChatApp();

    void onEnter(HardwareManager &hw);
    void onExit(HardwareManager &hw);
    void update(HardwareManager &hw);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw);
    void render(Canvas &canvas, const ColorTheme &theme, HardwareManager &hw);

    // Serial diagnostic self-test (verifies 204B wire format, ESP-NOW radio, LittleFS persistence)
    void runSerialSelfTest(HardwareManager &hw);

    bool isActive() const { return _radioActive; }

private:
    static constexpr int MAX_THREADS    = 12; // Index 0 = ALL CHAT broadcast, 1..11 = 1-on-1 peers
    static constexpr int MAX_MSGS       = 36;
    static constexpr int RX_QUEUE_SIZE  = 16;
    static constexpr uint32_t ONLINE_TIMEOUT_MS = 8000;

    struct ChatMsg {
        bool     mine    = false;
        bool     acked   = false;
        uint16_t seq     = 0;
        char     sender[16] = {0};
        char     text[181]  = {0};
        uint8_t  hour    = 0;
        uint8_t  minute  = 0;
    };

    struct ChatThread {
        bool     used         = false;
        bool     isBroadcast  = false;
        uint8_t  mac[6]       = {0};
        char     nick[16]     = {0};
        uint32_t lastSeenMs   = 0;
        int      unread       = 0;
        int      msgCount     = 0;
        ChatMsg  msgs[MAX_MSGS];
    };

    struct RxItem {
        uint8_t       srcMac[6];
        CgbChatPacket pkt;
    };

    enum class View : uint8_t {
        LOBBY = 0,
        ROOM,
        KEYBOARD_MSG,
        KEYBOARD_NICK,
    };

    enum class LobbyTab : uint8_t {
        NEARBY = 0,
        SAVED,
    };

    void ensureInitialized();
    void loadNickname();
    void saveNickname();
    void loadAllHistoryFromFs();
    void saveThreadToFs(int threadIdx);
    void clearThread(int threadIdx);

    bool startRadio();
    void stopRadio();
    void sendPacket(const uint8_t *dstMac, CgbChatPktType type, uint16_t seq, const char *text = nullptr);
    void sendBeaconReq();

    int  findOrCreateThread(const uint8_t *mac, const char *nick);
    bool isThreadOnline(int idx, uint32_t now) const;
    void appendMessage(int threadIdx, bool mine, uint16_t seq, const char *sender,
                       const char *text, uint8_t hour, uint8_t minute, bool persist);
    void drainRxQueue(HardwareManager &hw);

    // UI helpers
    void renderLobby(Canvas &canvas, const ColorTheme &theme);
    void renderRoom(Canvas &canvas, const ColorTheme &theme);
    void renderKeyboard(Canvas &canvas, const ColorTheme &theme);
    bool handleLobbyTouch(const TouchEvent &ev);
    bool handleRoomTouch(const TouchEvent &ev);
    bool handleKeyboardTouch(const TouchEvent &ev, HardwareManager &hw);
    void appendUtf8Char(const char *s);
    void backspaceUtf8();

    static void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len);
    static void onEspNowSend(const uint8_t *mac, uint8_t status);
    static ChatApp *s_instance;

    bool        _storageLoaded  = false;
    bool        _radioActive    = false;
    View        _view           = View::LOBBY;
    LobbyTab    _lobbyTab       = LobbyTab::NEARBY;
    int         _activeThread   = 0;
    int         _lastRoomIdx    = -1;
    int         _lobbyScroll    = 0;
    int         _msgScroll      = 0;
    uint16_t    _nextSeq        = 1;
    uint32_t    _enterMs        = 0;
    uint32_t    _lastBeaconMs   = 0;
    uint8_t     _localMac[6]    = {0};
    char        _myNick[16]     = {0};

    // Keyboard state (4 pages: 0=АБВ, 1=abc, 2=ABC, 3=123)
    uint8_t     _kbPage         = 0;
    char        _inputBuf[180]  = {0};
    int         _inputLen       = 0;

    // PSRAM-allocated threads
    ChatThread *_threads        = nullptr;

    // Lock-free-ish ring buffer fed by ESP-NOW recv ISR/WiFi task
    RxItem       _rxQueue[RX_QUEUE_SIZE];
    volatile int _rxHead        = 0;
    volatile int _rxTail        = 0;
    portMUX_TYPE _rxMux         = portMUX_INITIALIZER_UNLOCKED;
};
