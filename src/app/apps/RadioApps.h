#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"
#include "CgbHtmlControl.h"

#include <RadioLib.h>

// ============================================================================
// 1. Real ESP32-S3 Wi-Fi Scanner, Connect + On-Screen Keyboard & NTP Sync
//    + SoftAP CGB HTML control pages (reverse of NOTES captive portal)
// ============================================================================
class WifiApp {
public:
    WifiApp();

    void onEnter();
    void onExit(); // leave WI-FI UI → WIFI_OFF (no PS_NONE overnight)
    void suspendForSleep(); // same as onExit; called on display sleep
    // Returns true if UI should redraw
    bool update(HardwareManager &hw, ThemeManager &themes);
    // Returns true if user wants to exit to APPS_GRID
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw, ThemeManager &themes);
    void render(Canvas &c, const ColorTheme &theme, const ThemeManager &themes);

    bool isEnabled() const      { return _enabled; }
    void setStaAllowed(bool allowed) { _staAllowed = allowed; }
    bool isKeyboardOpen() const { return _kbOpen || _html.keyboardOpen(); }
    bool isHtmlControlOpen() const { return _html.active(); }
    bool isOverlayOpen() const { return isKeyboardOpen() || isHtmlControlOpen(); }

    // From AI app WIFI button: enable STA if needed and kick a fresh scan (non-blocking)
    void ensureOnAndScan();

    // Serial diagnostic: parse fixture HTML → widgets (no radio)
    void runWebSelfTest();

private:
    struct NetEntry {
        char ssid[33];
        int32_t rssi;
        int32_t channel;
        bool encrypted;
        uint8_t bssid[6];
        bool hasBssid;
    };

    void setEnabled(bool on);
    void startScan();
    void startConnect(const char *ssid, const char *pass,
                      int32_t channel = 0, const uint8_t *bssid = nullptr);
    void beginArmedConnect();
    void hardenStaRadio();
    void startNtpSync();
    void loadSavedCreds();
    void saveCreds(const char *ssid, const char *pass);
    void scheduleHtmlProbe(uint32_t delayMs = 800);
    void tryHtmlProbe();
    bool isSoftApLikeLink() const;
    static bool isCgbDeviceSsid(const char *ssid);

    bool handleKeyboardTouch(int x, int y, HardwareManager &hw);
    void renderMain(Canvas &c, const ColorTheme &theme, const ThemeManager &themes);
    void renderKeyboard(Canvas &c, const ColorTheme &theme);

    bool _enabled = false;
    bool _staAllowed = true; // PROCESSES WI-FI toggle
    bool _scanning = false;
    bool _connecting = false;
    bool _ntpSyncing = false;
    uint32_t _pendingScanAtMs = 0;
    uint32_t _connectStartMs = 0;
    uint32_t _ntpStartMs = 0;
    uint32_t _lastPollMs = 0;

    static constexpr int MAX_NETS = 16;
    NetEntry _nets[MAX_NETS];
    int _netCount = 0;
    int _page = 0;

    char _savedSsid[33] = {0};
    char _savedPass[65] = {0};
    char _statusMsg[40] = "WI-FI OFF";

    // On-screen password keyboard state
    bool _kbOpen = false;
    uint8_t _kbPage = 0; // 0=lower, 1=upper, 2=digits/sym
    char _targetSsid[33] = {0};
    char _passBuf[65] = {0};

    // SoftAP HTML control (after successful join)
    CgbHtmlControl _html;
    bool     _htmlProbePending = false;
    bool     _htmlProbeFailed  = false;
    uint32_t _htmlProbeAtMs    = 0;
    uint8_t  _htmlProbeTries   = 0;
    uint8_t  _cgbPassAttempt   = 0; // 0=empty/user, 1=tried 12345678
    bool     _joinIsCgbDevice  = false;

    // Deferred SoftAP/router join (disconnect → settle → begin with channel/BSSID)
    bool     _connectArmed     = false;
    uint32_t _connectArmedAtMs = 0;
    char     _joinSsid[33]     = {0};
    char     _joinPass[65]     = {0};
    int32_t  _joinChannel      = 0;
    uint8_t  _joinBssid[6]     = {0};
    bool     _joinHasBssid     = false;
};

// ============================================================================
// 2. Real U-Blox GNSS / GPS App (AXP2101 BLDO1 3.3V, UART1 @ 38400)
// ============================================================================
class GpsApp {
public:
    GpsApp();

    bool update(HardwareManager &hw);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw, ThemeManager &themes);
    void render(Canvas &c, const ColorTheme &theme, const ThemeManager &themes, const HardwareManager &hw);

private:
    void feedByte(char ch);
    void parseSentence(const char *line);
    void syncRtcFromGps(HardwareManager &hw, const ThemeManager &themes);

    char _lineBuf[128];
    int _lineLen = 0;

    uint32_t _sentencesOk = 0;
    uint32_t _lastSentenceMs = 0;
    uint32_t _lastRenderTickMs = 0;

    uint8_t _fixType = 0; // 0=NO FIX, 1=NO FIX, 2=2D, 3=3D
    bool _rmcValid = false;
    int _sats = 0;
    double _lat = 0.0;
    double _lon = 0.0;
    float _altM = 0.0f;
    float _speedKmh = 0.0f;
    float _hdop = 99.9f;

    bool _hasUtcTime = false;
    bool _hasUtcDate = false;
    uint16_t _utcYear = 2026;
    uint8_t _utcMon = 1, _utcDay = 1;
    uint8_t _utcHr = 0, _utcMin = 0, _utcSec = 0;

    char _syncMsg[32] = {0};
    uint32_t _syncMsgUntilMs = 0;
};

// ============================================================================
// 3. Shared Real SX1262 Hardware Controller (ALDO3 3.3V + XL9555 RF_SW)
// ============================================================================
class Sx1262Driver {
public:
    enum class Modem : uint8_t {
        NONE = 0,
        LORA,
        FSK
    };

    Sx1262Driver();

    bool powerOnAndInit(HardwareManager &hw, float freqMhz = 433.0f, float bwKhz = 125.0f,
                        uint8_t sf = 9, int8_t powerDbm = 14);
    bool initFsk(HardwareManager &hw, float freqMhz, int8_t powerDbm = 10);
    void powerOff(HardwareManager &hw);

    bool isReady() const { return _ready; }
    Modem modem() const  { return _modem; }
    int lastErr() const  { return _lastErr; }
    SX1262 *radio()      { return _radio; }

    bool configureLoRa(float freqMhz, float bwKhz, uint8_t sf, int8_t powerDbm = 14);
    bool startRxListen();
    bool consumeDio1Irq();

private:
    bool ensureHardwareObjects(HardwareManager &hw);

    Module *_mod = nullptr;
    SX1262 *_radio = nullptr;
    bool _ready = false;
    Modem _modem = Modem::NONE;
    float _tcxoVolts = 1.8f;
    int _lastErr = 0;
};

// ============================================================================
// 4. Sub-GHz LoRa Text Messaging App (Custom TX Compose + Non-blocking RX)
// ============================================================================
class LoraApp {
public:
    explicit LoraApp(Sx1262Driver &drv);

    void onEnter(HardwareManager &hw);
    void onExit(HardwareManager &hw); // stop RX + power rail when leaving
    bool update(HardwareManager &hw);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw);
    void render(Canvas &c, const ColorTheme &theme);

    bool isKeyboardOpen() const { return _kbOpen; }
    bool isRadioActive() const { return _rxListening; }
    void setRadioAllowed(bool allowed) { _radioAllowed = allowed; }

private:
    struct ChatMsg {
        bool isTx;
        uint8_t hour;
        uint8_t minute;
        float rssi;
        float snr;
        char text[49];
    };

    void applyConfig(HardwareManager &hw);
    void sendMessage(HardwareManager &hw, const char *text);
    void pushMsg(bool isTx, const WatchTime &wt, const char *text, float rssi, float snr);
    bool handleKeyboardTouch(int x, int y, HardwareManager &hw);
    void renderMain(Canvas &c, const ColorTheme &theme);
    void renderKeyboard(Canvas &c, const ColorTheme &theme);

    Sx1262Driver &_drv;
    bool _rxListening = false;
    bool _radioAllowed = true; // PROCESSES LORA WAIT toggle
    float _freqMhz = 433.0f;
    uint8_t _modemPreset = 1; // 0=SF7/125, 1=SF9/125, 2=SF11/125, 3=SF7/250, 4=SF12/125
    uint32_t _txCount = 0;
    uint32_t _rxCount = 0;
    char _status[40] = "RADIO OFF";

    static constexpr int MAX_MSGS = 12;
    ChatMsg _msgs[MAX_MSGS];
    int _msgCount = 0;
    int _scrollPage = 0;

    // On-screen message composer keyboard
    bool _kbOpen = false;
    uint8_t _kbPage = 0; // 0=UPPER, 1=lower, 2=123/SYM
    char _draftBuf[49] = {0};
};

// ============================================================================
// 5. Dual-Mode RF App: Sub-GHz RSSI Spectrum Scanner + Real RF Signal Generator
// ============================================================================
class RfScanApp {
public:
    enum class Tab : uint8_t {
        SCAN = 0,
        GEN
    };

    enum class GenMode : uint8_t {
        CW = 0,
        FSK,
        PULSE,
        CHIRP
    };

    explicit RfScanApp(Sx1262Driver &drv);

    void onEnter(HardwareManager &hw);
    void onExit(HardwareManager &hw);
    bool update(HardwareManager &hw);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw);
    void render(Canvas &c, const ColorTheme &theme);

    bool isRadioActive() const { return _drv.isReady(); }
    void setRadioAllowed(bool allowed) { _radioAllowed = allowed; }

private:
    void resetBins();
    float binFreq(int idx) const;

    void startGen(HardwareManager &hw);
    void stopGen(HardwareManager &hw, bool powerDown);
    void applyGenParams(HardwareManager &hw);

    bool handleScanTouch(int x, int y, HardwareManager &hw);
    bool handleGenTouch(int x, int y, HardwareManager &hw);
    void renderScan(Canvas &c, const ColorTheme &theme);
    void renderGen(Canvas &c, const ColorTheme &theme);

    Sx1262Driver &_drv;
    Tab _tab = Tab::SCAN;

    // SCAN state
    static constexpr int BIN_COUNT = 32;
    uint8_t _band = 0; // 0=433, 1=868, 2=915
    bool _paused = false;
    bool _radioAllowed = true; // PROCESSES RADIO RX toggle
    int _curBin = 0;
    float _curRssi[BIN_COUNT];
    float _peakRssi[BIN_COUNT];
    float _globalPeakDbm = -125.0f;
    float _globalPeakFreq = 433.0f;
    float _floorDbm = -120.0f;
    uint32_t _lastStepMs = 0;

    // GEN state
    float _genFreqMhz = 433.92f;
    GenMode _genMode = GenMode::CW;
    uint8_t _txPwrIdx = 1; // 0=2dBm, 1=10dBm, 2=17dBm, 3=22dBm
    bool _pulseSlow = false; // false=200ms, true=500ms
    bool _genActive = false;
    bool _pulseCarrierOn = false;
    uint32_t _genStartMs = 0;
    uint32_t _genLastTickMs = 0;
    uint32_t _genBurstCount = 0;

    char _status[40] = "RADIO OFF";
};
