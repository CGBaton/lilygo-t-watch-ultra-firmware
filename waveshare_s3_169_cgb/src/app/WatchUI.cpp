#include "WatchUI.h"
#include "BootAnimation.h"
#include "../gfx/CgbBrand.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <stdio.h>
#include <string.h>

namespace {

static const char *const kWdayNames[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
static const char *const kMonNames[13] = {
    "---", "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
    "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
};

static const char *const kAppLabels[6] = {
    "CHAT", "CALC", "NOTES", "WI-FI", "AI", "SETTINGS"
};

} // namespace

WatchUI::WatchUI(HardwareManager &hw, ThemeManager &themes)
    : _hw(hw), _themes(themes) {}

void WatchUI::begin() {
    _screen         = Screen::WATCHFACE;
    _lastActivityMs = millis();
    _dirty          = true;
    render();
}

void WatchUI::enterScreen(Screen next) {
    if (_screen == next) return;

    // Clean exit hooks for apps that own Wi-Fi / BLE / PSRAM buffers
    if (_screen == Screen::APP_CHAT)  _chatApp.onExit(_hw);
    if (_screen == Screen::APP_NOTES) _notesApp.onExit();
    if (_screen == Screen::APP_WIFI)  _wifiApp.onExit();
    if (_screen == Screen::APP_AI)    _aiApp.onExit();

    _screen = next;
    _dirty  = true;

    if (_screen == Screen::APP_CHAT)  _chatApp.onEnter(_hw);
    if (_screen == Screen::APP_CALC)  _calcApp.onEnter();
    if (_screen == Screen::APP_NOTES) _notesApp.onEnter();
    if (_screen == Screen::APP_WIFI)  _wifiApp.onEnter();
    if (_screen == Screen::APP_TIMER) _timerApp.onEnter();
    if (_screen == Screen::APP_AI)    _aiApp.onEnter();
    if (_screen == Screen::SETTINGS_TIME) {
        _editDt    = _hw.getDateTime();
        _editField = 0;
    }
}

void WatchUI::update() {
    const uint32_t now = millis();
    _hw.update();

    // Background updates for active apps & countdown timer
    _timerApp.update(_hw, _themes);
    if (_screen == Screen::APP_CHAT)  _chatApp.update(_hw);
    if (_screen == Screen::APP_NOTES) _notesApp.update();
    if (_screen == Screen::APP_WIFI)  _wifiApp.update(_hw, _themes);
    if (_screen == Screen::APP_AI && _aiApp.update()) _dirty = true;

    // Physical button (PWR GPIO40 or BOOT GPIO0): wake / back / sleep
    if (_hw.hasPowerButtonClick()) {
        _lastActivityMs = now;
        if (_hw.isScreenSleeping()) {
            _hw.wakeScreen();
            _dirty = true;
        } else if (_screen != Screen::WATCHFACE) {
            if (_screen == Screen::SETTINGS_THEME ||
                _screen == Screen::SETTINGS_DISPLAY ||
                _screen == Screen::SETTINGS_TIME ||
                _screen == Screen::SETTINGS_SYSTEM ||
                _screen == Screen::APP_TIMER) {
                // TIMER is under Settings (TORCH replaced by AI on launcher)
                enterScreen(Screen::SETTINGS_MENU);
            } else if (_screen == Screen::LAUNCHER) {
                enterScreen(Screen::WATCHFACE);
            } else {
                enterScreen(Screen::LAUNCHER);
            }
        } else {
            _hw.enterScreenSleep();
            return;
        }
    }

    // Poll touch
    TouchEvent ev;
    if (_hw.pollTouch(ev)) {
        _lastActivityMs = now;
        if (_hw.isScreenSleeping()) {
            _hw.wakeScreen();
            _dirty = true;
            return;
        }
        onTouch(ev);
        _dirty = true;
    }

    if (_hw.isScreenSleeping()) {
        delay(15);
        return;
    }

    // Auto-sleep check (inhibit during AI ask or Notes Wi-Fi AP portal)
    const uint16_t sleepSec = _themes.sleepTimeoutSec();
    const bool keepAwake = (_screen == Screen::APP_AI && _aiApp.isBusy()) ||
                           (_screen == Screen::APP_NOTES && _notesApp.isApActive());
    if (sleepSec > 0 && !keepAwake && (now - _lastActivityMs >= static_cast<uint32_t>(sleepSec) * 1000u)) {
        // Turn off radio cleanly if sleeping out of CHAT/WIFI/AI
        if (_screen == Screen::APP_CHAT || _screen == Screen::APP_WIFI ||
            _screen == Screen::APP_AI) {
            enterScreen(Screen::WATCHFACE);
        }
        _hw.enterScreenSleep();
        return;
    }

    // Periodic redraw triggers (watchface seconds, timer 10Hz, chat/wifi/ai live status)
    if (_screen == Screen::WATCHFACE) {
        WatchDateTime dt = _hw.getDateTime();
        if (dt.second != _lastSecRendered) {
            _lastSecRendered = dt.second;
            _dirty = true;
        }
    } else if (_screen == Screen::APP_TIMER) {
        if (now - _lastRenderMs >= 100) _dirty = true;
    } else if (_screen == Screen::APP_CHAT || _screen == Screen::APP_WIFI ||
               _screen == Screen::APP_AI ||
               (_screen == Screen::APP_NOTES && _notesApp.isApActive())) {
        if (now - _lastRenderMs >= 250) _dirty = true;
    }

    if (_dirty) {
        render();
        _dirty        = false;
        _lastRenderMs = now;
    }
}

void WatchUI::onTouch(const TouchEvent &ev) {
    switch (_screen) {
        case Screen::WATCHFACE:
            if (ev.type == GestureType::SWIPE_UP || ev.type == GestureType::SWIPE_DOWN) {
                enterScreen(Screen::LAUNCHER);
            } else if (ev.type == GestureType::TAP && ev.y >= 220) {
                enterScreen(Screen::LAUNCHER);
            }
            break;

        case Screen::LAUNCHER:
            if (ev.type == GestureType::SWIPE_DOWN || ev.type == GestureType::SWIPE_RIGHT) {
                enterScreen(Screen::WATCHFACE);
                return;
            }
            if (ev.type == GestureType::TAP) {
                if (ev.y < 44 && ev.x < 68) { enterScreen(Screen::WATCHFACE); return; }
                // 2x3 grid: x=14..226 (2 cols of 108), y=48..258 (3 rows of 70)
                if (ev.y >= 46 && ev.y <= 264) {
                    int col = (ev.x < 120) ? 0 : 1;
                    int row = (ev.y - 46) / 72;
                    if (row >= 0 && row < 3) {
                        int idx = row * 2 + col;
                        static const Screen kTargets[6] = {
                            Screen::APP_CHAT, Screen::APP_CALC,
                            Screen::APP_NOTES, Screen::APP_WIFI,
                            Screen::APP_AI, Screen::SETTINGS_MENU
                        };
                        enterScreen(kTargets[idx]);
                    }
                }
            }
            break;

        case Screen::APP_CHAT:
            if (!_chatApp.handleTouch(ev, _hw)) enterScreen(Screen::LAUNCHER);
            break;

        case Screen::APP_CALC:
            if (!_calcApp.handleTouch(ev)) enterScreen(Screen::LAUNCHER);
            break;

        case Screen::APP_NOTES:
            if (!_notesApp.handleTouch(ev)) enterScreen(Screen::LAUNCHER);
            break;

        case Screen::APP_WIFI:
            if (!_wifiApp.handleTouch(ev, _hw, _themes)) enterScreen(Screen::LAUNCHER);
            break;

        case Screen::APP_TIMER:
            if (!_timerApp.handleTouch(ev)) enterScreen(Screen::SETTINGS_MENU);
            break;

        case Screen::APP_AI:
            if (!_aiApp.handleTouch(ev)) enterScreen(Screen::LAUNCHER);
            break;

        case Screen::SETTINGS_MENU:
            if (ev.type == GestureType::SWIPE_RIGHT) { enterScreen(Screen::LAUNCHER); return; }
            if (ev.type == GestureType::TAP) {
                if (ev.y < 44 && ev.x < 68) { enterScreen(Screen::LAUNCHER); return; }
                if (ev.y >= 48) {
                    int row = (ev.y - 48) / 42;
                    if (row == 0) { _themeScroll = 0; enterScreen(Screen::SETTINGS_THEME); }
                    else if (row == 1) enterScreen(Screen::SETTINGS_DISPLAY);
                    else if (row == 2) enterScreen(Screen::SETTINGS_TIME);
                    else if (row == 3) enterScreen(Screen::APP_TIMER);
                    else if (row == 4) enterScreen(Screen::SETTINGS_SYSTEM);
                }
            }
            break;

        case Screen::SETTINGS_THEME:
            if (ev.type == GestureType::SWIPE_RIGHT) { enterScreen(Screen::SETTINGS_MENU); return; }
            if (ev.type == GestureType::SWIPE_UP)   { if (_themeScroll < 2) _themeScroll++; return; }
            if (ev.type == GestureType::SWIPE_DOWN) { if (_themeScroll > 0) _themeScroll--; return; }
            if (ev.type == GestureType::TAP) {
                if (ev.y < 44 && ev.x < 68) { enterScreen(Screen::SETTINGS_MENU); return; }
                if (ev.y >= 48) {
                    int idx = (ev.y - 48) / 38 + _themeScroll;
                    if (idx >= 0 && idx < ThemeManager::THEME_COUNT) {
                        _themes.setTheme(static_cast<uint8_t>(idx));
                    }
                }
            }
            break;

        case Screen::SETTINGS_DISPLAY:
            if (ev.type == GestureType::SWIPE_RIGHT) { enterScreen(Screen::SETTINGS_MENU); return; }
            if (ev.type == GestureType::TAP) {
                if (ev.y < 44 && ev.x < 68) { enterScreen(Screen::SETTINGS_MENU); return; }
                // Row 0: Brightness [- / +] (y=54..108)
                if (ev.y >= 54 && ev.y <= 112) {
                    int b = _themes.brightness();
                    b += (ev.x < 120) ? -30 : 30;
                    if (b < 30) b = 30;
                    if (b > 255) b = 255;
                    _themes.setBrightness(static_cast<uint8_t>(b));
                    _hw.display().setBrightness(_themes.brightness());
                }
                // Row 1: Sleep Timeout cycle (y=120..174)
                else if (ev.y >= 120 && ev.y <= 178) {
                    uint16_t cur = _themes.sleepTimeoutSec();
                    uint16_t nxt = (cur == 15) ? 30 : (cur == 30) ? 60 : (cur == 60) ? 0 : 15;
                    _themes.setSleepTimeoutSec(nxt);
                }
                // Row 2: Timer Finish Beep ON/OFF (y=186..244)
                else if (ev.y >= 186 && ev.y <= 248) {
                    _themes.setTimerBeepEnabled(!_themes.timerBeepEnabled());
                }
            }
            break;

        case Screen::SETTINGS_TIME:
            if (ev.type == GestureType::SWIPE_RIGHT) { enterScreen(Screen::SETTINGS_MENU); return; }
            if (ev.type == GestureType::TAP) {
                if (ev.y < 44 && ev.x < 68) { enterScreen(Screen::SETTINGS_MENU); return; }
                // Field selector (y=50..118): 6 chips in 2x3 grid
                if (ev.y >= 50 && ev.y <= 122) {
                    int r = (ev.y - 50) / 36;
                    int c = (ev.x - 12) / 72;
                    if (r >= 0 && r < 2 && c >= 0 && c < 3) _editField = static_cast<uint8_t>(r * 3 + c);
                }
                // [-] / [+] adjust row (y=134..188)
                else if (ev.y >= 134 && ev.y <= 192) {
                    int delta = (ev.x < 120) ? -1 : 1;
                    switch (_editField) {
                        case 0: _editDt.hour   = static_cast<uint8_t>((_editDt.hour + 24 + delta) % 24); break;
                        case 1: _editDt.minute = static_cast<uint8_t>((_editDt.minute + 60 + delta) % 60); break;
                        case 2: _editDt.day    = static_cast<uint8_t>(((_editDt.day - 1 + 31 + delta) % 31) + 1); break;
                        case 3: _editDt.month  = static_cast<uint8_t>(((_editDt.month - 1 + 12 + delta) % 12) + 1); break;
                        case 4:
                            _editDt.year = static_cast<uint16_t>(_editDt.year + delta);
                            if (_editDt.year < 2024) _editDt.year = 2024;
                            if (_editDt.year > 2050) _editDt.year = 2050;
                            break;
                        case 5:
                            _themes.setUtcOffsetHours(static_cast<int8_t>(_themes.utcOffsetHours() + delta));
                            break;
                    }
                }
                // [SAVE TO RTC] button (y=204..254)
                else if (ev.y >= 200) {
                    _editDt.second = 0;
                    _hw.setDateTime(_editDt);
                    enterScreen(Screen::SETTINGS_MENU);
                }
            }
            break;

        case Screen::SETTINGS_SYSTEM:
            if (ev.type == GestureType::SWIPE_RIGHT) { enterScreen(Screen::SETTINGS_MENU); return; }
            if (ev.type == GestureType::TAP) {
                if (ev.y < 44 && ev.x < 68) { enterScreen(Screen::SETTINGS_MENU); return; }
                // Replay Boot Intro (y=166..206)
                if (ev.y >= 166 && ev.y <= 210) {
                    BootAnimation::play(_hw, _themes);
                    enterScreen(Screen::WATCHFACE);
                }
                // Reboot (y=216..258)
                else if (ev.y >= 216 && ev.y <= 262) {
                    delay(80);
                    ESP.restart();
                }
            }
            break;
    }
}

void WatchUI::render() {
    DisplayST7789 &disp = _hw.display();
    Canvas canvas(disp.frameBuffer(), disp.width(), disp.height());
    const ColorTheme &theme = _themes.current();

    canvas.clear(0x0000);
    if (_screen == Screen::WATCHFACE || _screen == Screen::LAUNCHER) {
        CgbBrand::drawHudBackground(canvas, theme, 210);
    }

    switch (_screen) {
        case Screen::WATCHFACE:        renderWatchface(canvas, theme); break;
        case Screen::LAUNCHER:         renderLauncher(canvas, theme); break;
        case Screen::APP_CHAT:         _chatApp.render(canvas, theme, _hw); break;
        case Screen::APP_CALC:         _calcApp.render(canvas, theme); break;
        case Screen::APP_NOTES:        _notesApp.render(canvas, theme); break;
        case Screen::APP_WIFI:         _wifiApp.render(canvas, theme); break;
        case Screen::APP_TIMER:        _timerApp.render(canvas, theme); break;
        case Screen::APP_AI:           _aiApp.render(canvas, theme); break;
        case Screen::SETTINGS_MENU:    renderSettingsMenu(canvas, theme); break;
        case Screen::SETTINGS_THEME:   renderSettingsTheme(canvas, theme); break;
        case Screen::SETTINGS_DISPLAY: renderSettingsDisplay(canvas, theme); break;
        case Screen::SETTINGS_TIME:    renderSettingsTime(canvas, theme); break;
        case Screen::SETTINGS_SYSTEM:  renderSettingsSystem(canvas, theme); break;
        default: break;
    }

    disp.present(false);
}

void WatchUI::renderWatchface(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 155);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 74);

    // Top mini CGB CAD logo (safely inset from rounded corners)
    CgbBrand::drawCgbLogo(canvas, 120.0f, 30.0f, 14.0f, theme.primary, 235);

    // Battery / power readout
    PowerTelemetry pwr = _hw.getPowerTelemetry();
    char batTxt[16];
    if (pwr.batteryPresent) {
        snprintf(batTxt, sizeof(batTxt), "%d%% %.2fV", pwr.batteryPercent, pwr.batteryMv / 1000.0f);
    } else {
        snprintf(batTxt, sizeof(batTxt), "USB PWR");
    }
    canvas.drawTextCentered(120, 50, batTxt, 1, colDim, 1);

    // Large crisp octagonal CGB clock digits (HH:MM)
    WatchDateTime dt = _hw.getDateTime();
    const float digW = 42.0f;
    const float digH = 82.0f;
    const float strk = 9.5f;
    const float gap  = 6.0f;
    const float colW = 14.0f;
    const float totalW = digW * 4.0f + gap * 2.0f + colW + 8.0f;
    const float x0 = (240.0f - totalW) * 0.5f;
    const float y0 = 78.0f;

    canvas.drawCyberDigit(dt.hour / 10, x0,                     y0, digW, digH, strk, colHi);
    canvas.drawCyberDigit(dt.hour % 10, x0 + digW + gap,        y0, digW, digH, strk, colHi);

    // Geometric colon (subtle 1Hz pulse)
    uint16_t colonCol = (dt.second & 1) ? colDim : colHi;
    int cx = static_cast<int>(x0 + digW * 2.0f + gap + 4.0f + colW * 0.5f);
    canvas.fillChamferRect(cx - 3, static_cast<int>(y0 + 22), 7, 7, 2, colonCol);
    canvas.fillChamferRect(cx - 3, static_cast<int>(y0 + 52), 7, 7, 2, colonCol);

    float xMin = x0 + digW * 2.0f + gap + colW + 8.0f;
    canvas.drawCyberDigit(dt.minute / 10, xMin,                 y0, digW, digH, strk, colHi);
    canvas.drawCyberDigit(dt.minute % 10, xMin + digW + gap,    y0, digW, digH, strk, colHi);

    // Seconds progress bar + digital seconds
    const int barX = 30, barW = 180, barY = 176;
    canvas.drawHLine(barX, barY, barW, colDim);
    int fillW = (barW * dt.second) / 59;
    if (fillW > 0) canvas.fillRect(barX, barY - 1, fillW, 3, colHi);

    char secStr[8];
    snprintf(secStr, sizeof(secStr), ":%02u", static_cast<unsigned>(dt.second));
    canvas.drawTextCentered(120, 186, secStr, 2, colMid, 1);

    // Date & weekday
    const char *wd = (dt.weekday < 7) ? kWdayNames[dt.weekday] : "---";
    const char *mn = (dt.month >= 1 && dt.month <= 12) ? kMonNames[dt.month] : "---";
    char dateStr[24];
    snprintf(dateStr, sizeof(dateStr), "%s %02u %s %04u",
             wd, static_cast<unsigned>(dt.day), mn, static_cast<unsigned>(dt.year));
    canvas.drawTextCentered(120, 212, dateStr, 1, colHi, 1);

    // Subtle bottom chevron hint to swipe up for 2x3 app grid
    canvas.drawChevron(120, 246, 8, 5, -1, 2, colMid);
    canvas.drawTextCentered(120, 256, "APPS", 1, colDim, 1);
}

void WatchUI::drawLauncherIcon(Canvas &canvas, int idx, int cx, int cy, uint16_t color) {
    switch (idx) {
        case 0: // CHAT speech bubble
            canvas.drawChamferRect(cx - 14, cy - 11, 28, 18, 4, 2, color);
            canvas.drawLine(cx - 6, cy + 7, cx - 10, cy + 13, color);
            canvas.drawLine(cx - 10, cy + 13, cx + 1, cy + 7, color);
            canvas.fillRect(cx - 7, cy - 3, 3, 3, color);
            canvas.fillRect(cx - 1, cy - 3, 3, 3, color);
            canvas.fillRect(cx + 5, cy - 3, 3, 3, color);
            break;
        case 1: // CALC grid
            canvas.drawChamferRect(cx - 12, cy - 13, 24, 26, 3, 2, color);
            canvas.drawHLine(cx - 8, cy - 5, 16, color);
            canvas.fillRect(cx - 7, cy + 1, 4, 4, color);
            canvas.fillRect(cx - 1, cy + 1, 4, 4, color);
            canvas.fillRect(cx + 5, cy + 1, 4, 4, color);
            canvas.fillRect(cx - 7, cy + 7, 4, 4, color);
            canvas.fillRect(cx - 1, cy + 7, 10, 4, color);
            break;
        case 2: // NOTES page
            canvas.drawChamferRect(cx - 11, cy - 13, 22, 26, 4, 2, color);
            canvas.drawHLine(cx - 6, cy - 5, 12, color);
            canvas.drawHLine(cx - 6, cy + 0, 12, color);
            canvas.drawHLine(cx - 6, cy + 5, 8, color);
            break;
        case 3: // WI-FI arcs
            canvas.fillCircle(cx, cy + 9, 2, color);
            canvas.drawLine(cx - 6, cy + 3, cx, cy - 1, color);
            canvas.drawLine(cx, cy - 1, cx + 6, cy + 3, color);
            canvas.drawLine(cx - 11, cy - 2, cx, cy - 8, color);
            canvas.drawLine(cx, cy - 8, cx + 11, cy - 2, color);
            canvas.drawLine(cx - 15, cy - 7, cx, cy - 14, color);
            canvas.drawLine(cx, cy - 14, cx + 15, cy - 7, color);
            break;
        case 4: // AI spark / BT
            canvas.drawLine(cx, cy - 12, cx, cy + 12, color);
            canvas.drawLine(cx - 12, cy, cx + 12, cy, color);
            canvas.drawLine(cx - 8, cy - 8, cx + 8, cy + 8, color);
            canvas.drawLine(cx + 8, cy - 8, cx - 8, cy + 8, color);
            canvas.fillCircle(cx, cy, 3, color);
            break;
        case 5: // SETTINGS gear/oct
            canvas.drawChamferRect(cx - 12, cy - 12, 24, 24, 6, 2, color);
            canvas.drawCircle(cx, cy, 4, color);
            break;
    }
}

void WatchUI::renderLauncher(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 24);

    // Header
    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    CgbBrand::drawCgbLogo(canvas, 120.0f, 24.0f, 12.0f, theme.primary, 235);

    // Clean 2x3 App Grid
    for (int i = 0; i < 6; ++i) {
        int col = i % 2;
        int row = i / 2;
        int bx  = 14 + col * 110;
        int by  = 48 + row * 72;
        int bw  = 102;
        int bh  = 64;

        canvas.fillChamferRect(bx, by, bw, bh, 8, colBg);
        canvas.drawChamferRect(bx, by, bw, bh, 8, 1, colMid);
        drawLauncherIcon(canvas, i, bx + bw / 2, by + 24, colHi);
        canvas.drawTextCentered(bx + bw / 2, by + 48, kAppLabels[i], 1, colHi, 1);
    }
}

void WatchUI::renderSettingsMenu(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawTextCentered(120, 17, "SETTINGS", 2, colHi, 1);

    static const char *kItems[5] = {
        "THEME", "DISPLAY & PWR", "TIME & DATE", "TIMER", "SYSTEM"
    };
    const char *sub[5] = {
        _themes.current().shortName,
        "", "", "STOPWATCH", "INFO / REBOOT"
    };

    for (int i = 0; i < 5; ++i) {
        int y = 48 + i * 42;
        canvas.fillChamferRect(12, y, 216, 36, 6, colBg);
        canvas.drawChamferRect(12, y, 216, 36, 6, 1, colDim);
        canvas.drawText(22, y + 7, kItems[i], 2, colHi, 1);
        if (sub[i][0]) {
            canvas.drawTextRight(202, y + 14, sub[i], 1, colMid, 1);
        }
        canvas.drawChevron(214, y + 18, 4, 4, 2, 1, colMid);
    }
}

void WatchUI::renderSettingsTheme(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawTextCentered(120, 17, "THEME", 2, colHi, 1);

    for (int i = _themeScroll; i < ThemeManager::THEME_COUNT; ++i) {
        int slot = i - _themeScroll;
        int y = 48 + slot * 38;
        if (y + 32 > 266) break;
        const ColorTheme &t = _themes.themeAt(static_cast<uint8_t>(i));
        bool sel = (i == _themes.themeIndex());
        uint16_t sw = Canvas::rgb(t.primary);

        canvas.fillChamferRect(12, y, 216, 32, 5, sel ? colBg : 0x0000);
        canvas.drawChamferRect(12, y, 216, 32, 5, sel ? 2 : 1, sel ? sw : colDim);
        canvas.fillChamferRect(20, y + 8, 16, 16, 3, sw);
        canvas.drawText(44, y + 12, t.name, 1, sel ? sw : colHi, 1);
    }
}

void WatchUI::renderSettingsDisplay(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawTextCentered(120, 17, "DISPLAY", 2, colHi, 1);

    // Brightness
    canvas.fillChamferRect(12, 54, 216, 54, 6, colBg);
    canvas.drawChamferRect(12, 54, 216, 54, 6, 1, colMid);
    char bStr[24];
    snprintf(bStr, sizeof(bStr), "BRIGHTNESS: %d%%", (_themes.brightness() * 100) / 255);
    canvas.drawTextCentered(120, 62, bStr, 1, colHi, 1);
    canvas.drawText(26, 82, "-", 2, colHi, 1);
    canvas.drawTextRight(214, 82, "+", 2, colHi, 1);
    int bw = (130 * _themes.brightness()) / 255;
    canvas.drawHLine(55, 89, 130, colDim);
    canvas.fillRect(55, 87, bw, 5, colHi);

    // Sleep Timeout
    canvas.fillChamferRect(12, 120, 216, 54, 6, colBg);
    canvas.drawChamferRect(12, 120, 216, 54, 6, 1, colDim);
    canvas.drawTextCentered(120, 130, "SCREEN SLEEP", 1, colDim, 1);
    char sStr[16];
    if (_themes.sleepTimeoutSec() == 0) strcpy(sStr, "NEVER");
    else snprintf(sStr, sizeof(sStr), "%u SEC", static_cast<unsigned>(_themes.sleepTimeoutSec()));
    canvas.drawTextCentered(120, 148, sStr, 2, colHi, 1);

    // Timer Finish Alert (UI taps are always silent)
    canvas.fillChamferRect(12, 186, 216, 54, 6, colBg);
    canvas.drawChamferRect(12, 186, 216, 54, 6, 1, colDim);
    canvas.drawTextCentered(120, 196, "TIMER FINISH BEEP", 1, colDim, 1);
    canvas.drawTextCentered(120, 214, _themes.timerBeepEnabled() ? "ON (TAPS SILENT)" : "OFF (ALL SILENT)",
                            1, colHi, 1);
}

void WatchUI::renderSettingsTime(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawTextCentered(120, 17, "TIME & RTC", 2, colHi, 1);

    char vals[6][12];
    snprintf(vals[0], 12, "H:%02u", _editDt.hour);
    snprintf(vals[1], 12, "M:%02u", _editDt.minute);
    snprintf(vals[2], 12, "D:%02u", _editDt.day);
    snprintf(vals[3], 12, "MO:%02u", _editDt.month);
    snprintf(vals[4], 12, "%04u", _editDt.year);
    snprintf(vals[5], 12, "UTC%+d", static_cast<int>(_themes.utcOffsetHours()));

    for (int i = 0; i < 6; ++i) {
        int r = i / 3, c = i % 3;
        int bx = 12 + c * 74;
        int by = 52 + r * 36;
        bool sel = (i == _editField);
        canvas.fillChamferRect(bx, by, 68, 30, 5, sel ? colHi : colBg);
        canvas.drawChamferRect(bx, by, 68, 30, 5, 1, sel ? colHi : colDim);
        canvas.drawTextCentered(bx + 34, by + 11, vals[i], 1, sel ? 0x0000 : colHi, 1);
    }

    // [-] / [+] buttons
    canvas.fillChamferRect(12, 136, 104, 48, 6, colBg);
    canvas.drawChamferRect(12, 136, 104, 48, 6, 1, colMid);
    canvas.drawTextCentered(64, 150, "-", 3, colHi, 1);

    canvas.fillChamferRect(124, 136, 104, 48, 6, colBg);
    canvas.drawChamferRect(124, 136, 104, 48, 6, 1, colMid);
    canvas.drawTextCentered(176, 150, "+", 3, colHi, 1);

    // Save button
    canvas.fillChamferRect(12, 204, 216, 44, 7, colHi);
    canvas.drawTextCentered(120, 219, "SAVE TO RTC", 2, 0x0000, 1);
}

void WatchUI::renderSettingsSystem(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawTextCentered(120, 17, "SYSTEM", 2, colHi, 1);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    PowerTelemetry pwr = _hw.getPowerTelemetry();

    canvas.fillChamferRect(12, 48, 216, 108, 6, colBg);
    canvas.drawChamferRect(12, 48, 216, 108, 6, 1, colDim);

    char l1[32], l2[32], l3[32], l4[32], l5[32];
    snprintf(l1, sizeof(l1), "BOARD: WS S3 1.69");
    snprintf(l2, sizeof(l2), "MAC: %02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(l3, sizeof(l3), "PSRAM: %u KB", static_cast<unsigned>(ESP.getPsramSize() / 1024));
    snprintf(l4, sizeof(l4), "FS: %u/%u KB",
             static_cast<unsigned>(LittleFS.usedBytes() / 1024),
             static_cast<unsigned>(LittleFS.totalBytes() / 1024));
    snprintf(l5, sizeof(l5), "BAT: %dmV (%d%%) RTC:%s",
             pwr.batteryMv, pwr.batteryPercent, _hw.hasRtc() ? "OK" : "NO");

    canvas.drawText(20, 58,  l1, 1, colHi, 1);
    canvas.drawText(20, 76,  l2, 1, colMid, 1);
    canvas.drawText(20, 94,  l3, 1, colMid, 1);
    canvas.drawText(20, 112, l4, 1, colMid, 1);
    canvas.drawText(20, 130, l5, 1, colMid, 1);

    canvas.fillChamferRect(12, 168, 216, 38, 6, colBg);
    canvas.drawChamferRect(12, 168, 216, 38, 6, 1, colMid);
    canvas.drawTextCentered(120, 180, "REPLAY INTRO", 2, colHi, 1);

    canvas.fillChamferRect(12, 216, 216, 38, 6, colHi);
    canvas.drawTextCentered(120, 228, "REBOOT", 2, 0x0000, 1);
}

void WatchUI::handleSerialCommand(const char *line) {
    if (!line || !*line) return;

    if (strcmp(line, "I2CSCAN") == 0) {
        _hw.scanI2cToSerial();
        return;
    }

    if (strcmp(line, "GETTIME") == 0) {
        WatchDateTime dt = _hw.getDateTime();
        Serial.printf("TIME %04u-%02u-%02u %02u:%02u:%02u WDAY=%u UTC%+d RTC=%s\n",
                      dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second,
                      dt.weekday, static_cast<int>(_themes.utcOffsetHours()),
                      _hw.hasRtc() ? "PCF85063" : "SW");
        return;
    }

    if (strncmp(line, "SETTIME ", 8) == 0) {
        unsigned y, mo, d, h, mi, s;
        if (sscanf(line + 8, "%u %u %u %u %u %u", &y, &mo, &d, &h, &mi, &s) == 6) {
            WatchDateTime dt;
            dt.year   = static_cast<uint16_t>(y);
            dt.month  = static_cast<uint8_t>(mo);
            dt.day    = static_cast<uint8_t>(d);
            dt.hour   = static_cast<uint8_t>(h);
            dt.minute = static_cast<uint8_t>(mi);
            dt.second = static_cast<uint8_t>(s);
            _hw.setDateTime(dt);
            _dirty = true;
            Serial.printf("SETTIME OK %04u-%02u-%02u %02u:%02u:%02u\n", y, mo, d, h, mi, s);
        } else {
            Serial.println("SETTIME ERR usage: SETTIME YYYY MM DD HH MM SS");
        }
        return;
    }

    if (strcmp(line, "CHATTEST") == 0) {
        _chatApp.runSerialSelfTest(_hw);
        return;
    }

    if (strcmp(line, "NOTESTEST") == 0) {
        _notesApp.runSerialSelfTest();
        return;
    }

    if (strcmp(line, "WIFISCAN") == 0) {
        _wifiApp.runSerialScan();
        return;
    }

    if (strcmp(line, "BATTEST") == 0) {
        PowerTelemetry pwr = _hw.getPowerTelemetry();
        Serial.printf("BATTEST mv=%d pct=%d present=%d usb=%d\n",
                      pwr.batteryMv, pwr.batteryPercent,
                      pwr.batteryPresent ? 1 : 0, pwr.usbPowered ? 1 : 0);
        return;
    }

    if (strcmp(line, "AITEST") == 0) {
        _aiApp.runSelfTest();
        return;
    }

    if (strcmp(line, "INFO") == 0) {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        Serial.printf("INFO board=Waveshare_ESP32-S3-Touch-LCD-1.69 MAC=%02X:%02X:%02X:%02X:%02X:%02X "
                      "Flash=%uMB PSRAM=%uKB LittleFS=%uKB Touch=%d(0x%02X) RTC=%d IMU=%d(0x%02X)\n",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                      static_cast<unsigned>(ESP.getFlashChipSize() / (1024 * 1024)),
                      static_cast<unsigned>(ESP.getPsramSize() / 1024),
                      static_cast<unsigned>(LittleFS.totalBytes() / 1024),
                      _hw.hasTouch() ? 1 : 0, _hw.touchChipId(),
                      _hw.hasRtc() ? 1 : 0,
                      _hw.hasImu() ? 1 : 0, _hw.imuWhoAmI());
        return;
    }

    Serial.printf("UNKNOWN CMD: %s (use I2CSCAN, GETTIME, SETTIME, CHATTEST, NOTESTEST, WIFISCAN, BATTEST, AITEST, INFO)\n", line);
}
