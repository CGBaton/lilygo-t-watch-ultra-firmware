#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"

#include <WebServer.h>
#include <WiFiUdp.h>
#include <stdint.h>
#include <stddef.h>

// Classroom AI: SoftAP Chrome (CGB-WATCH / 192.168.4.1).
// Selective captive DNS only (connectivitycheck* → SoftAP). Never wildcard * for WAN/LLM.
// Captive sheet opens portal; Chrome fetch uses LTE for the model.
class AiApp {
public:
    static constexpr size_t MAX_QUERY  = 160;
    static constexpr size_t MAX_ANSWER = 1800;

    static constexpr const char *AP_SSID = "CGB-WATCH";
    static constexpr const char *BLE_ADV_NAME = "CGB-AI";
    static constexpr const char *NUS_SERVICE_UUID = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
    static constexpr const char *NUS_RX_UUID     = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";
    static constexpr const char *NUS_TX_UUID     = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E";

    void onEnter(HardwareManager &hw);
    void onExit(); // stops SoftAP; BLE soft-stop (radio free for Chat/Notes)
    void stopAllRadios(); // hard radio teardown before Chat / ESP-NOW
    bool update(); // true if UI should redraw; safe off-screen for SoftAP pump
    bool handleTouch(const TouchEvent &ev); // true = leave to APPS_GRID
    void render(Canvas &c, const ColorTheme &theme);

    void onDisplaySleep();
    void onDisplayWake();

    bool wantsOpenWifi() const { return false; }
    void clearOpenWifi() {}
    bool isBusy() const { return _awaitingAnswer; }
    bool softApActive() const { return _portalActive; }
    bool bleRunning() const { return _bleReady; }
    bool bleConnected() const { return _bleConnected; }
    bool allowAdvertise() const { return _bleReady && !_displayAsleep && !_portalActive; }
    bool blocksAutoSleep() const { return _portalActive; }

    void runSelfTest();

    void onBleConnect(bool connected);
    void onBleRx(const uint8_t *data, size_t len);

private:
    enum class View : uint8_t { MAIN = 0, KEYBOARD };
    enum class KbPage : uint8_t { RU = 0, LOWER, UPPER, SYM };
    enum class Transport : uint8_t { SOFTAP = 0, BLE };

    void refreshStatus();
    bool startSoftAp();
    void stopSoftAp();
    void registerWebRoutes();
    void handleHttpRoot();
    void handleHttpStatus();
    void handleHttpPending();
    void handleHttpAnswer();
    void handleHttpAskPhone();
    void handleHttpCaptiveSheet(); // 200 HTML → Xiaomi login sheet (not 204)
    void softApSetupDnsForCaptiveOnly();
    bool startSelectiveDns();
    void stopSelectiveDns();
    void pumpSelectiveDns();
    static bool dnsNameIsCaptive(const char *nameLower);
    void pumpSoftAp();

    void startBle();
    void stopBle();
    void userToggleBle();
    void startAsk(const char *query);
    void cancelAsk();
    void pollIncoming();
    void handlePhoneLine(const char *line);
    bool notifyTx(const char *utf8Line);
    void applyAnswer(const char *payload, const char *source);
    void appendAnswerUtf8(const char *payload);

    static void utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str);
    static size_t utf8CharLen(uint8_t lead);
    static size_t utf8SafeCopyLen(const char *s, size_t maxBytes);
    static void utf8Del(char *buf, size_t &len);
    static void truncUtf8(char *dst, size_t dstCap, const char *src, int maxCp);
    static const char *stripBom(const char *s);
    static void jsonEscapeAppend(String &out, const char *s);

    void renderMain(Canvas &c, const ColorTheme &theme);
    void renderKeyboard(Canvas &c, const ColorTheme &theme);
    bool handleMainTouch(const TouchEvent &ev);
    bool handleKeyboardTouch(const TouchEvent &ev);

    View     _view = View::MAIN;
    KbPage   _kbPage = KbPage::RU;
    Transport _transport = Transport::SOFTAP;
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
    char     _status[48] = "WIFI OFF";
    char     _source[24] = {};

    // SoftAP portal + selective captive DNS (UDP/53)
    bool     _portalActive = false;
    int      _lastClientCount = -1;
    uint32_t _lastStatusMs = 0;
    WebServer _web{80};
    WiFiUDP  _dnsUdp;
    bool     _dnsActive = false;
    char     _pendingQuery[MAX_QUERY] = {};
    bool     _pendingFresh = false;
    uint32_t _pendingId = 0;

    // BLE optional fallback
    bool     _bleReady = false;
    bool     _bleConnected = false;
    bool     _awaitingAnswer = false;
    bool     _answerStarted = false;
    uint32_t _askStartedMs = 0;
    volatile bool _displayAsleep = false;
    uint32_t _sleepPeerSinceMs = 0;
    static constexpr uint32_t kSleepPeerTimeoutMs = 5UL * 60UL * 1000UL;

    static constexpr size_t RX_ACC_CAP = 1536;
    char     _rxAcc[RX_ACC_CAP] = {};
    size_t   _rxAccLen = 0;

    volatile bool _evtConnect = false;
    volatile bool _evtDisconnect = false;
    volatile bool _evtRx = false;
    char     _rxPending[768] = {};
    volatile size_t _rxPendingLen = 0;
};
