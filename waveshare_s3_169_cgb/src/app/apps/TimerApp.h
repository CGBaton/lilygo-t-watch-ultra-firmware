#pragma once

#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"
#include "../../gfx/Canvas.h"

class TimerApp {
public:
    TimerApp();

    void onEnter();
    void update(HardwareManager &hw, const ThemeManager &themes);
    bool handleTouch(const TouchEvent &ev);
    void render(Canvas &canvas, const ColorTheme &theme);

private:
    enum class Mode : uint8_t {
        STOPWATCH = 0,
        COUNTDOWN,
    };

    Mode     _mode          = Mode::STOPWATCH;

    // Stopwatch
    bool     _swRunning     = false;
    uint32_t _swStartMs     = 0;
    uint32_t _swAccumMs     = 0;

    // Countdown
    bool     _cdRunning     = false;
    bool     _cdDoneAlert   = false;
    uint32_t _cdSetSec      = 60;
    uint32_t _cdRemMs       = 60000;
    uint32_t _cdLastTickMs  = 0;
};
