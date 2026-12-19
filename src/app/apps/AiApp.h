#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"

#include <stdint.h>
#include <stddef.h>

// Thin-client AI over Bluetooth LE (phone holds internet).
// Watch advertises Nordic UART–style GATT; companion app calls AI HTTP.
// UI never blocks on network; BLE I/O is non-blocking.
class AiApp {
public:
    static constexpr size_t MAX_QUERY  = 160;
    static constexpr size_t MAX_ANSWER = 8000;

    // Nordic UART Service (NUS) UUIDs — phone discovers CGB-AI
    static constexpr const char *BLE_ADV_NAME = "CGB-AI";
    static constexpr const char *NUS_SERVICE_UUID = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
    static constexpr const char *NUS_RX_UUID     = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"; // phone → watch (write)
    static constexpr const char *NUS_TX_UUID     = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"; // watch → phone (notify)

    void onEnter(HardwareManager &hw);
    void onExit(); // leaves AI UI — BLE advertise/link stop (battery)
    void stopAllRadios(); // soft-stop BLE before Chat / Notes SoftAP / ESP-NOW
    bool update(); // true if UI should redraw; safe to call off-screen
    bool handleTouch(const TouchEvent &ev); // true = leave to APPS_GRID
    void render(Canvas &c, const ColorTheme &theme);

    // Display sleep: soft-stop BLE immediately (no peer keep). Wake re-advertises
    // only if the AI app was open (in-session).
    void onDisplaySleep();
    void onDisplayWake();
    bool aiSessionActive() const { return _aiSession; }

    // SoftAP is Notes-only; AI is BLE. Stubs keep WatchUI call sites compiling.
    bool wantsOpenWifi() const { return false; }
    void clearOpenWifi() {}
    bool softApActive() const { return false; }
    bool blocksAutoSleep() const { return false; }
    bool isBusy() const { return _awaitingAnswer; }
    bool bleRunning() const { return _bleReady; }
    void setBleWaitAllowed(bool allowed) { _bleWaitAllowed = allowed; }
    void resumeBleIfAllowed(); // start BLE again if AI session is open
    bool bleConnected() const { return _bleConnected; }
    bool allowAdvertise() const { return _bleReady && !_displayAsleep && _aiSession; }
    bool wantsBleAfterWake() const { return _resumeBleOnWake; }

    void runSelfTest(); // offline only — never blocks

    // Called from NimBLE callbacks (keep tiny / non-blocking)
    void onBleConnect(bool connected);
    void onBleRx(const uint8_t *data, size_t len);

private:
    enum class View : uint8_t { MAIN = 0, KEYBOARD };
    enum class KbPage : uint8_t { RU = 0, LOWER, UPPER, SYM };

    void refreshBtStatus();
    void startBle();
    void stopBle();          // soft stop peers + adv (stack kept)
    void userDisconnect();   // OFF button: drop link, then re-advertise
    void startAskBle(const char *query);
    void cancelAsk();
    void pollIncoming();
    void handlePhoneLine(const char *line);
    bool notifyTx(const char *utf8Line);
    void appendAnswerUtf8(const char *payload);

    static void utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str);
    static size_t utf8CharLen(uint8_t lead);
    static size_t utf8SafeCopyLen(const char *s, size_t maxBytes);
    static void utf8Del(char *buf, size_t &len);
    static void truncUtf8(char *dst, size_t dstCap, const char *src, int maxCp);
    static const char *stripBom(const char *s);

    void renderMain(Canvas &c, const ColorTheme &theme);
    void renderKeyboard(Canvas &c, const ColorTheme &theme);
    bool handleMainTouch(const TouchEvent &ev);
    bool handleKeyboardTouch(const TouchEvent &ev);

    View     _view = View::MAIN;
    KbPage   _kbPage = KbPage::RU;
    bool     _dirty = true;
    int      _scrollY = 0;
    int      _answerLines = 0;
    int      _dragLastY = -1;

    char     _query[MAX_QUERY] = {};
    size_t   _queryLen = 0;
    char     _draft[MAX_QUERY] = {};
    size_t   _draftLen = 0;
    char     _answer[MAX_ANSWER] = {};
    size_t   _answerLen = 0;
    char     _status[40] = "BT WAIT";
    char     _source[24] = {};

    bool     _bleReady = false;
    bool     _bleConnected = false;
    bool     _awaitingAnswer = false;
    bool     _answerStarted = false;
    uint32_t _askStartedMs = 0;
    volatile bool _displayAsleep = false;
    bool     _resumeBleOnWake = false; // AI session was open before sleep → advertise on wake
    bool     _aiSession = false;       // true only while AI app is open (or AIBLE diag)
    bool     _bleWaitAllowed = true;   // PROCESSES BLE WAIT toggle

    // RX line assembly (phone may fragment writes across BLE packets)
    static constexpr size_t RX_ACC_CAP = 4096;
    char     _rxAcc[RX_ACC_CAP] = {};
    size_t   _rxAccLen = 0;

    // Cross-callback flags (NimBLE callbacks → UI thread)
    volatile bool _evtConnect = false;
    volatile bool _evtDisconnect = false;
    volatile bool _evtRx = false;
    // Hold a burst of A: chunks until the UI thread drains them.
    char     _rxPending[4096] = {};
    volatile size_t _rxPendingLen = 0;

    static constexpr int ANS_WRAP_LINES = 180;
    static constexpr int ANS_WRAP_BYTES = 96;
    char     _wrapLines[ANS_WRAP_LINES][ANS_WRAP_BYTES] = {};
};
