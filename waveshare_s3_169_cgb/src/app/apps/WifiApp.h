#pragma once

#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"
#include "../../gfx/Canvas.h"

class WifiApp {
public:
    WifiApp();

    void onEnter();
    void onExit();
    void update(HardwareManager &hw, const ThemeManager &themes);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw, const ThemeManager &themes);
    void render(Canvas &canvas, const ColorTheme &theme);

    void runSerialScan();

private:
    static constexpr int MAX_NETS = 16;

    struct NetItem {
        char    ssid[33] = {0};
        int32_t rssi     = -90;
        bool    secured  = true;
    };

    enum class View : uint8_t {
        LIST = 0,
        PASSWORD,
    };

    void startAsyncScan();
    void connectSelected(const char *ssid, const char *pass, HardwareManager &hw, const ThemeManager &themes);
    void syncNtpToRtc(HardwareManager &hw, const ThemeManager &themes);
    void loadSavedCreds();
    void saveCreds(const char *ssid, const char *pass);

    void appendChar(const char *s);
    void backspace();

    View     _view        = View::LIST;
    NetItem  _nets[MAX_NETS];
    int      _netCount    = 0;
    int      _scroll      = 0;
    bool     _scanning    = false;
    bool     _connecting  = false;
    uint32_t _connectStartMs = 0;
    bool     _ntpDone     = false;

    char     _status[32]     = "IDLE";
    char     _savedSsid[33]  = {0};
    char     _savedPass[65]  = {0};
    char     _selSsid[33]    = {0};

    uint8_t  _kbPage         = 1; // default abc
    char     _passBuf[65]    = {0};
    int      _passLen        = 0;
};
