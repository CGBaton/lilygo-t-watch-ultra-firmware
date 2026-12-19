#pragma once

#include "../hw/HardwareManager.h"
#include "../gfx/Canvas.h"
#include "ThemeManager.h"
#include "apps/CalcApp.h"
#include "apps/RadioApps.h"
#include "apps/UtilityApps.h"
#include "apps/NotesApp.h"
#include "apps/ChatApp.h"
#include "apps/EspApp.h"
#include "apps/AiApp.h"

class WatchUI {
public:
    enum class Screen : uint8_t {
        WATCHFACE = 0,
        APPS_GRID,
        SETTINGS_MENU,
        THEME,
        DISPLAY_PWR,
        DATETIME,
        SYSTEM,
        SD_MEMORY,
        PROCESSES,
        APP_CALC,
        APP_WIFI,
        APP_CHAT,
        APP_LORA,
        APP_RFSCAN,
        APP_NOTES,
        APP_ESP,
        APP_AI
    };

    enum class IconId : uint8_t {
        SETTINGS_GEAR = 0,
        CALC_GRID,
        WIFI_WAVE,
        CHAT_BUBBLE,
        LORA_ANTENNA,
        RF_SPECTRUM,
        NOTES_DOC,
        ESP_CHIP,
        AI_SPARK
    };

    struct LauncherItem {
        const char *label;
        IconId icon;
        Screen target;
    };

    WatchUI(HardwareManager &hw, ThemeManager &themes);

    void begin();
    void update();
    void forceRedraw() { _dirty = true; }
    NotesApp &notesApp() { return _notesApp; }
    ChatApp  &chatApp()  { return _chatApp; }
    EspApp   &espApp()   { return _espApp; }
    WifiApp  &wifiApp()  { return _wifiApp; }
    AiApp    &aiApp()    { return _aiApp; }

private:
    struct Rect {
        int x, y, w, h;
        bool contains(int px, int py) const {
            return px >= x && px < (x + w) && py >= y && py < (y + h);
        }
    };

    void handleTouch(const TouchEvent &ev);
    void handleWatchfaceTouch(const TouchEvent &ev);
    void handleAppsGridTouch(const TouchEvent &ev);
    void handleSettingsMenuTouch(const TouchEvent &ev);
    void handleThemeTouch(const TouchEvent &ev);
    void handleDisplayPwrTouch(const TouchEvent &ev);
    void handleDateTimeTouch(const TouchEvent &ev);
    void handleSystemTouch(const TouchEvent &ev);
    void handleSdMemoryTouch(const TouchEvent &ev);
    void handleProcessesTouch(const TouchEvent &ev);

    void render();
    void drawHeader(Canvas &c, const char *title, const char *rightText = nullptr);
    void drawBatteryWidget(Canvas &c, int rightX, int y, const BatteryInfo &batt);
    void drawLauncherIcon(Canvas &c, IconId icon, int cx, int cy, int radius, uint16_t fg, uint16_t bg);

    void renderWatchface(Canvas &c);
    void renderAppsGrid(Canvas &c);
    void renderSettingsMenu(Canvas &c);
    void renderTheme(Canvas &c);
    void renderDisplayPwr(Canvas &c);
    void renderDateTime(Canvas &c);
    void renderSystem(Canvas &c);
    void renderSdMemory(Canvas &c);
    void renderProcesses(Canvas &c);

    void resetInactivityTimer();
    void switchScreen(Screen next);
    void applyBrightnessFromSliderX(int touchX);
    bool isSettingsSubScreen(Screen s) const;
    void enterIdlePower();  // display sleep → radios + heavy work off (RTC kept)
    void leaveIdlePower();  // wake → restore CPU + BLE / app radios transparently
    void hideScreenOnly();  // DOWN button: panel off, current app keeps running
    void showHiddenScreen();
    bool radioAllowed(uint8_t idx) const;
    bool radioLive(uint8_t idx) const;
    void stopRadioProcess(uint8_t idx);
    void startRadioProcess(uint8_t idx);
    void applyRadioAllowFlags();
    void enforceDisabledRadios();

    HardwareManager &_hw;
    ThemeManager &_themes;

    // Modular watch apps
    CalcApp      _calcApp;
    WifiApp      _wifiApp;
    ChatApp      _chatApp;
    Sx1262Driver _sx1262;
    LoraApp      _loraApp;
    RfScanApp    _rfScanApp;
    NotesApp     _notesApp;
    EspApp       _espApp;
    AiApp        _aiApp;

    Screen _screen             = Screen::WATCHFACE;
    bool _dirty                = true;
    bool _gridOpenedBySwipeUp  = true;
    bool _wasScreenAsleep      = false;
    bool _chatSuspendedForSleep = false;
    bool _espSuspendedForSleep  = false;
    bool _rfSuspendedForSleep   = false;
    uint32_t _lastActMs        = 0;
    uint32_t _lastRenderMs     = 0;
    uint32_t _savedCpuMhz      = 0;
    uint8_t _lastSecond        = 255;

    WatchTime _editTime;
    bool _draggingSlider = false;
};
