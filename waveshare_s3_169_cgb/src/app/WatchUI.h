#pragma once

#include "../hw/HardwareManager.h"
#include "ThemeManager.h"
#include "../gfx/Canvas.h"
#include "apps/ChatApp.h"
#include "apps/CalcApp.h"
#include "apps/NotesApp.h"
#include "apps/WifiApp.h"
#include "apps/TimerApp.h"
#include "apps/AiApp.h"

class WatchUI {
public:
    WatchUI(HardwareManager &hw, ThemeManager &themes);

    void begin();
    void update();

    void handleSerialCommand(const char *line);
    AiApp &aiApp() { return _aiApp; }

private:
    enum class Screen : uint8_t {
        WATCHFACE = 0,
        LAUNCHER,
        APP_CHAT,
        APP_CALC,
        APP_NOTES,
        APP_WIFI,
        APP_TIMER,
        APP_AI,
        SETTINGS_MENU,
        SETTINGS_THEME,
        SETTINGS_DISPLAY,
        SETTINGS_TIME,
        SETTINGS_SYSTEM,
    };

    void enterScreen(Screen next);
    void onTouch(const TouchEvent &ev);
    void render();

    void renderWatchface(Canvas &canvas, const ColorTheme &theme);
    void renderLauncher(Canvas &canvas, const ColorTheme &theme);
    void renderSettingsMenu(Canvas &canvas, const ColorTheme &theme);
    void renderSettingsTheme(Canvas &canvas, const ColorTheme &theme);
    void renderSettingsDisplay(Canvas &canvas, const ColorTheme &theme);
    void renderSettingsTime(Canvas &canvas, const ColorTheme &theme);
    void renderSettingsSystem(Canvas &canvas, const ColorTheme &theme);

    void drawLauncherIcon(Canvas &canvas, int idx, int cx, int cy, uint16_t color);

    HardwareManager &_hw;
    ThemeManager    &_themes;

    Screen   _screen          = Screen::WATCHFACE;
    bool     _dirty           = true;
    uint32_t _lastActivityMs  = 0;
    uint32_t _lastRenderMs    = 0;
    uint8_t  _lastSecRendered = 255;

    // Settings sub-screen state
    int           _themeScroll = 0;
    WatchDateTime _editDt;
    uint8_t       _editField   = 0; // 0=H,1=M,2=D,3=Mo,4=Y,5=UTC

    // Compact suite: CHAT CALC NOTES WIFI AI SETTINGS (+ TIMER in settings)
    ChatApp  _chatApp;
    CalcApp  _calcApp;
    NotesApp _notesApp;
    WifiApp  _wifiApp;
    TimerApp _timerApp;
    AiApp    _aiApp;
};
