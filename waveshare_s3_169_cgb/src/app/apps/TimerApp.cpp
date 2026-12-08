#include "TimerApp.h"

#include <Arduino.h>
#include <stdio.h>

TimerApp::TimerApp() {}

void TimerApp::onEnter() {
    // Preserve running stopwatch/countdown across screen visits
}

void TimerApp::update(HardwareManager &hw, const ThemeManager &themes) {
    if (_cdRunning) {
        uint32_t now = millis();
        uint32_t dt  = now - _cdLastTickMs;
        _cdLastTickMs = now;
        if (dt >= _cdRemMs) {
            _cdRemMs     = 0;
            _cdRunning   = false;
            _cdDoneAlert = true;
            // Optional brief buzzer alert ONLY on countdown completion
            hw.timerAlertBeep(themes.timerBeepEnabled());
        } else {
            _cdRemMs -= dt;
        }
    }
}

bool TimerApp::handleTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) return false;
    if (ev.type != GestureType::TAP) return true;

    if (ev.y < 44 && ev.x < 68) return false;

    // Mode tabs: STOPWATCH | COUNTDOWN (y=44..74)
    if (ev.y >= 44 && ev.y <= 76) {
        _mode = (ev.x < 120) ? Mode::STOPWATCH : Mode::COUNTDOWN;
        return true;
    }

    if (_mode == Mode::STOPWATCH) {
        // Bottom buttons (y=196..250): [START/STOP] [RESET]
        if (ev.y >= 186) {
            if (ev.x < 130) {
                if (_swRunning) {
                    _swAccumMs += millis() - _swStartMs;
                    _swRunning = false;
                } else {
                    _swStartMs = millis();
                    _swRunning = true;
                }
            } else {
                _swRunning = false;
                _swAccumMs = 0;
            }
        }
        return true;
    }

    // COUNTDOWN controls
    // Adjust row (y=148..184): [-1M] [+1M] [+10S] when stopped
    if (!_cdRunning && ev.y >= 146 && ev.y <= 188) {
        _cdDoneAlert = false;
        if (ev.x < 82) {
            _cdSetSec = (_cdSetSec > 60) ? (_cdSetSec - 60) : 10;
        } else if (ev.x < 158) {
            _cdSetSec = (_cdSetSec + 60 <= 3600) ? (_cdSetSec + 60) : 3600;
        } else {
            _cdSetSec = (_cdSetSec + 10 <= 3600) ? (_cdSetSec + 10) : 3600;
        }
        _cdRemMs = _cdSetSec * 1000u;
        return true;
    }

    // Start/Pause & Reset row (y=196..252)
    if (ev.y >= 194) {
        _cdDoneAlert = false;
        if (ev.x < 130) {
            if (_cdRunning) {
                _cdRunning = false;
            } else {
                if (_cdRemMs == 0) _cdRemMs = _cdSetSec * 1000u;
                _cdLastTickMs = millis();
                _cdRunning    = true;
            }
        } else {
            _cdRunning = false;
            _cdRemMs   = _cdSetSec * 1000u;
        }
    }
    return true;
}

void TimerApp::render(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawTextCentered(120, 17, "TIMER", 2, colHi, 1);

    // Mode tabs
    for (int t = 0; t < 2; ++t) {
        int tx = (t == 0) ? 12 : 124;
        bool active = (t == 0 && _mode == Mode::STOPWATCH) ||
                      (t == 1 && _mode == Mode::COUNTDOWN);
        canvas.fillChamferRect(tx, 46, 104, 26, 5, active ? colHi : colBg);
        canvas.drawChamferRect(tx, 46, 104, 26, 5, 1, active ? colHi : colDim);
        canvas.drawTextCentered(tx + 52, 55, (t == 0) ? "STOPWATCH" : "COUNTDOWN",
                                1, active ? 0x0000 : colMid, 1);
    }

    if (_mode == Mode::STOPWATCH) {
        uint32_t totalMs = _swAccumMs + (_swRunning ? (millis() - _swStartMs) : 0);
        uint32_t mins = (totalMs / 60000u) % 100u;
        uint32_t secs = (totalMs / 1000u) % 60u;
        uint32_t ds   = (totalMs / 100u) % 10u;

        char buf[16];
        snprintf(buf, sizeof(buf), "%02lu:%02lu.%lu",
                 static_cast<unsigned long>(mins),
                 static_cast<unsigned long>(secs),
                 static_cast<unsigned long>(ds));
        canvas.fillChamferRect(14, 96, 212, 68, 8, colBg);
        canvas.drawChamferRect(14, 96, 212, 68, 8, 1, colMid);
        canvas.drawTextCentered(120, 118, buf, 3, colHi, 1);

        canvas.fillChamferRect(14, 196, 114, 48, 7, colHi);
        canvas.drawTextCentered(71, 213, _swRunning ? "PAUSE" : "START", 2, 0x0000, 1);

        canvas.fillChamferRect(136, 196, 90, 48, 7, colBg);
        canvas.drawChamferRect(136, 196, 90, 48, 7, 1, colMid);
        canvas.drawTextCentered(181, 213, "RESET", 2, colHi, 1);
        return;
    }

    // Countdown readout
    uint32_t remSec = (_cdRemMs + 999u) / 1000u;
    uint32_t mins   = remSec / 60u;
    uint32_t secs   = remSec % 60u;
    char buf[16];
    snprintf(buf, sizeof(buf), "%02lu:%02lu",
             static_cast<unsigned long>(mins),
             static_cast<unsigned long>(secs));

    canvas.fillChamferRect(14, 84, 212, 56, 8, colBg);
    canvas.drawChamferRect(14, 84, 212, 56, 8, 1, _cdDoneAlert ? colHi : colMid);
    canvas.drawTextCentered(120, 100, _cdDoneAlert ? "TIME UP!" : buf, 3, colHi, 1);

    // Preset adjust buttons (enabled when stopped)
    static const char *kAdj[3] = {"-1M", "+1M", "+10S"};
    for (int i = 0; i < 3; ++i) {
        int bx = 14 + i * 72;
        canvas.fillChamferRect(bx, 150, 68, 34, 5, colBg);
        canvas.drawChamferRect(bx, 150, 68, 34, 5, 1, _cdRunning ? colDim : colMid);
        canvas.drawTextCentered(bx + 34, 163, kAdj[i], 1, _cdRunning ? colDim : colHi, 1);
    }

    canvas.fillChamferRect(14, 196, 114, 48, 7, colHi);
    canvas.drawTextCentered(71, 213, _cdRunning ? "PAUSE" : "START", 2, 0x0000, 1);

    canvas.fillChamferRect(136, 196, 90, 48, 7, colBg);
    canvas.drawChamferRect(136, 196, 90, 48, 7, 1, colMid);
    canvas.drawTextCentered(181, 213, "RESET", 2, colHi, 1);
}
