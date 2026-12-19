#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"
#include "CgbEspProto.h"

#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stdint.h>

class EspApp {
public:
    static constexpr int MAX_DEVICES   = 12;
    static constexpr int RX_QUEUE_SIZE = 24;

    void onEnter(HardwareManager &hw, ThemeManager &themes);
    void onExit(HardwareManager &hw, ThemeManager &themes);
    bool update(HardwareManager &hw, ThemeManager &themes, bool &outRequestWake);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw, ThemeManager &themes);
    void render(Canvas &c, const ColorTheme &theme);

    bool isTorchActive() const { return _remoteTorch; }
    bool isKeyboardOpen() const { return _view == View::KEYBOARD; }
    bool isRadioActive() const { return _radioActive; }
    void setRadioAllowed(bool allowed) { _radioAllowed = allowed; }

    // Serial diagnostic self-test (`ESPTEST`)
    void runSelfTest(HardwareManager &hw, ThemeManager &themes);

    // ESP-NOW static callback entry point (invoked by IDF v4/v5 trampolines)
    static void onEspNowRecvRaw(const uint8_t *mac, const uint8_t *data, int len, int8_t rssi, bool hasRssi);

private:
    enum class View : uint8_t {
        DEVICES = 0,
        CONTROL,
        KEYBOARD
    };

    enum class KbPage : uint8_t {
        RU = 0,
        LOWER,
        UPPER,
        SYM
    };

    struct DeviceInfo {
        uint8_t  mac[6];
        char     name[24];
        char     desc[24];
        uint8_t  widgetCount;
        uint8_t  flags;
        uint8_t  caps;
        int8_t   rssi;
        bool     hasRssi;
        uint32_t lastSeenMs;
        bool     online;
    };

    struct WidgetItem {
        uint8_t id;
        uint8_t type;
        uint8_t flags;
        int16_t minVal;
        int16_t maxVal;
        int16_t step;
        int16_t value;
        char    label[24];
        char    text[32];
        // Computed layout rect in virtual scroll space (y relative to content top 0)
        int16_t x;
        int16_t y;
        int16_t w;
        int16_t h;
    };

    struct RxItem {
        uint8_t      mac[6];
        int8_t       rssi;
        bool         hasRssi;
        CgbEspPacket pkt;
    };

    // ESP-NOW transport
    bool startEspNow();
    void stopEspNow();
    bool ensurePeer(const uint8_t mac[6]);
    bool sendRaw(const uint8_t destMac[6], const void *buf, size_t len);
    bool sendWatchScan(HardwareManager &hw);
    bool sendConnect(const uint8_t destMac[6]);
    bool sendCtrlEvent(uint8_t widgetId, CgbEspEventType ev, int16_t val, const char *text = nullptr);
    bool sendWatchInfo(HardwareManager &hw, ThemeManager &themes);
    bool sendHeartbeat();
    void sendBye(const uint8_t destMac[6]);

    // Protocol processing
    int  findDeviceByMac(const uint8_t mac[6]) const;
    int  upsertDevice(const uint8_t mac[6], const CgbEspDevHelloPkt &hello, int8_t rssi, bool hasRssi, uint32_t nowMs);
    void connectToDevice(int devIdx);
    void disconnectCurrent(bool notifyPeer);
    void clearUiWidgets();
    void upsertWidget(const CgbEspUiWidgetPkt &wp);
    void rebuildLayout();
    void processRxItem(const RxItem &item, HardwareManager &hw, ThemeManager &themes, bool &outRequestWake);
    void handleWatchCmd(const CgbEspWatchCmdPkt &cmd, HardwareManager &hw, ThemeManager &themes, bool &outRequestWake);
    void releaseHeldControl();

    // Touch handlers
    bool handleDevicesTouch(const TouchEvent &ev, HardwareManager &hw);
    bool handleControlTouch(const TouchEvent &ev, HardwareManager &hw, ThemeManager &themes);
    bool handleKeyboardTouch(const TouchEvent &ev);
    void applySliderFromX(WidgetItem &w, int touchX, bool forceSend);
    int16_t dpadDirAtPoint(const WidgetItem &w, int px, int py) const;

    // Rendering
    void renderTopBar(Canvas &c, const ColorTheme &theme,
                      const char *title, const char *rightLabel, bool rightBtn, bool rightActive = false);
    void renderDevices(Canvas &c, const ColorTheme &theme);
    void renderControl(Canvas &c, const ColorTheme &theme);
    void renderWidget(Canvas &c, const ColorTheme &theme, const WidgetItem &w, int screenY);
    void renderKeyboard(Canvas &c, const ColorTheme &theme);
    void renderToast(Canvas &c, const ColorTheme &theme);

    // UTF-8 helpers
    static void utf8PopBack(char *buf, size_t &len);
    static void utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str);

    // ESP-NOW static callbacks
    static void espNowRecvV4(const uint8_t *mac, const uint8_t *data, int len);
    void enqueueRxFromTask(const uint8_t *mac, const uint8_t *data, int len, int8_t rssi, bool hasRssi);

    // Runtime state
    bool     _radioActive        = false;
    bool     _radioAllowed       = true; // PROCESSES ESP-NOW toggle
    bool     _dirty              = true;
    View     _view               = View::DEVICES;
    uint8_t  _myMac[6]           = {};
    char     _watchName[16]      = {};
    uint16_t _txSeq              = 0;

    // Discovery state
    DeviceInfo _devices[MAX_DEVICES] = {};
    int        _deviceCount          = 0;
    int        _devicePage           = 0;
    bool       _scanning             = false;
    uint32_t   _scanEndMs            = 0;
    uint32_t   _lastScanTxMs         = 0;
    uint32_t   _lastPresenceCheckMs  = 0;

    // Connected device session
    bool     _hasTarget          = false;
    uint8_t  _targetMac[6]       = {};
    char     _targetName[24]     = {};
    bool     _targetOnline       = false;
    bool     _uiCommitted        = false;
    bool     _connectRetried     = false;
    uint32_t _connectSentMs      = 0;
    uint32_t _lastTargetRxMs     = 0;
    uint32_t _lastHbTxMs         = 0;
    bool     _allowWatchCmd      = true;

    // Dynamic widgets
    WidgetItem _widgets[CGB_ESP_MAX_WIDGETS] = {};
    int        _widgetCount                  = 0;
    int        _contentHeight                = 0;
    int        _scrollY                      = 0;

    // Active touch interaction (button hold, slider drag, D-pad hold)
    int8_t   _heldBtnIdx         = -1;
    int8_t   _dragSliderIdx      = -1;
    uint32_t _lastSliderTxMs     = 0;
    int8_t   _heldDpadIdx        = -1;
    int16_t  _heldDpadDir        = DPAD_STOP;

    // Watch command overlays
    char     _toastText[65]      = {};
    uint32_t _toastUntilMs       = 0;
    bool     _remoteTorch        = false;

    // Keyboard state (for W_INPUT)
    int8_t   _inputWidgetIdx     = -1;
    KbPage   _kbPage             = KbPage::RU;
    char     _draft[48]          = {};
    size_t   _draftLen           = 0;

    // Thread-safe RX ring buffer
    portMUX_TYPE _rxMux                  = portMUX_INITIALIZER_UNLOCKED;
    RxItem       _rxQueue[RX_QUEUE_SIZE] = {};
    volatile int _rxHead                 = 0;
    volatile int _rxTail                 = 0;

    static EspApp *s_active;
};
