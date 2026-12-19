#include "WatchUI.h"
#include "BootAnimation.h"
#include "../gfx/CgbBrand.h"
#include "../hw/SdManager.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <math.h>
#include <stdio.h>

namespace {

static const char *kWeekdays[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
static const char *kMonths[12]  = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                   "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

static uint8_t daysInMonthHelper(uint16_t y, uint8_t m) {
    static const uint8_t kD[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 30;
    uint8_t d = kD[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) d = 29;
    return d;
}

static const uint16_t kSleepOptions[5] = {15, 30, 60, 120, 0};
static const char *kSleepLabels[5]     = {"15S", "30S", "60S", "2M", "OFF"};

// Phone-style 3x3 Functions Grid layout constants (410x502 portrait AMOLED)
static constexpr int kGridCols     = 3;
static constexpr int kGridRows     = 3;
static constexpr int kGridTileSize = 104;
static constexpr int kGridGapX     = 22;
static constexpr int kGridStartX   = 27;
static constexpr int kGridStartY   = 96;
static constexpr int kGridRowPitch = 126;

static const WatchUI::LauncherItem kLauncherItems[9] = {
    {"SETTINGS", WatchUI::IconId::SETTINGS_GEAR, WatchUI::Screen::SETTINGS_MENU},
    {"CALC",     WatchUI::IconId::CALC_GRID,     WatchUI::Screen::APP_CALC},
    {"WI-FI",    WatchUI::IconId::WIFI_WAVE,     WatchUI::Screen::APP_WIFI},
    {"CHAT",     WatchUI::IconId::CHAT_BUBBLE,   WatchUI::Screen::APP_CHAT},
    {"LORA",     WatchUI::IconId::LORA_ANTENNA,  WatchUI::Screen::APP_LORA},
    {"RADIO",    WatchUI::IconId::RF_SPECTRUM,   WatchUI::Screen::APP_RFSCAN},
    {"NOTES",    WatchUI::IconId::NOTES_DOC,     WatchUI::Screen::APP_NOTES},
    {"ESP",      WatchUI::IconId::ESP_CHIP,      WatchUI::Screen::APP_ESP},
    {"AI",       WatchUI::IconId::AI_SPARK,      WatchUI::Screen::APP_AI},
};
static constexpr int kLauncherItemCount =
    static_cast<int>(sizeof(kLauncherItems) / sizeof(kLauncherItems[0]));

// Settings → PROCESSES: battery-draining radios / waits (bit = ThemeManager mask)
enum RadioProc : uint8_t {
    RP_BLE = 0,
    RP_WIFI,
    RP_SOFTAP,
    RP_ESPNOW,
    RP_LORA,
    RP_RADIO,
    RP_GPS,
    RP_IMU,
    RP_COUNT
};
static const char *kRadioProcNames[RP_COUNT] = {
    "BLE WAIT", "WI-FI", "SOFTAP", "ESP-NOW", "LORA WAIT", "RADIO RX", "GPS", "IMU"
};

static const char *screenName(WatchUI::Screen s) {
    switch (s) {
        case WatchUI::Screen::WATCHFACE:     return "WATCHFACE";
        case WatchUI::Screen::APPS_GRID:     return "APPS_GRID";
        case WatchUI::Screen::SETTINGS_MENU: return "SETTINGS_MENU";
        case WatchUI::Screen::THEME:         return "THEME";
        case WatchUI::Screen::DISPLAY_PWR:   return "DISPLAY_PWR";
        case WatchUI::Screen::DATETIME:      return "DATETIME";
        case WatchUI::Screen::SYSTEM:        return "SYSTEM";
        case WatchUI::Screen::SD_MEMORY:     return "SD_MEMORY";
        case WatchUI::Screen::PROCESSES:     return "PROCESSES";
        case WatchUI::Screen::APP_CALC:      return "CALC";
        case WatchUI::Screen::APP_WIFI:      return "WI-FI";
        case WatchUI::Screen::APP_CHAT:      return "CHAT";
        case WatchUI::Screen::APP_LORA:      return "LORA";
        case WatchUI::Screen::APP_RFSCAN:    return "RADIO";
        case WatchUI::Screen::APP_NOTES:     return "NOTES";
        case WatchUI::Screen::APP_ESP:       return "ESP";
        case WatchUI::Screen::APP_AI:        return "AI";
    }
    return "UNKNOWN";
}

} // namespace

WatchUI::WatchUI(HardwareManager &hw, ThemeManager &themes)
    : _hw(hw),
      _themes(themes),
      _loraApp(_sx1262),
      _rfScanApp(_sx1262) {}

void WatchUI::begin() {
    _hw.setHapticsEnabled(_themes.hapticsEnabled());
    _hw.display().setBrightness(_themes.brightness());
    _screen = Screen::WATCHFACE;
    _dirty  = true;
    applyRadioAllowFlags();
    resetInactivityTimer();
}

void WatchUI::resetInactivityTimer() {
    _lastActMs = millis();
}

bool WatchUI::isSettingsSubScreen(Screen s) const {
    return s == Screen::THEME || s == Screen::DISPLAY_PWR ||
           s == Screen::DATETIME || s == Screen::SYSTEM ||
           s == Screen::SD_MEMORY || s == Screen::PROCESSES;
}

bool WatchUI::radioAllowed(uint8_t idx) const {
    return _themes.processEnabled(idx);
}

bool WatchUI::radioLive(uint8_t idx) const {
    switch (idx) {
        case RP_BLE:    return _aiApp.bleRunning();
        case RP_WIFI:   return _wifiApp.isEnabled();
        case RP_SOFTAP: return _notesApp.isPortalRunning();
        case RP_ESPNOW: return _chatApp.isRadioActive() || _espApp.isRadioActive();
        case RP_LORA:   return _loraApp.isRadioActive();
        case RP_RADIO:  return _screen == Screen::APP_RFSCAN &&
                               (_rfScanApp.isRadioActive() || _hw.isLoraPowered());
        case RP_GPS:    return _hw.isGpsPowered();
        case RP_IMU:    return _hw.isSensorPowered();
        default:        return false;
    }
}

void WatchUI::stopRadioProcess(uint8_t idx) {
    switch (idx) {
        case RP_BLE:
            _aiApp.stopAllRadios();
            Serial.println("[PROC] BLE wait/advertise OFF");
            break;
        case RP_WIFI:
            _wifiApp.onExit();
            Serial.println("[PROC] WI-FI OFF");
            break;
        case RP_SOFTAP:
            if (_notesApp.isPortalRunning()) _notesApp.stopSoftAp();
            Serial.println("[PROC] SOFTAP OFF");
            break;
        case RP_ESPNOW:
            if (_chatApp.isRadioActive()) _chatApp.onExit(_hw);
            if (_espApp.isRadioActive()) _espApp.onExit(_hw, _themes);
            Serial.println("[PROC] ESP-NOW OFF");
            break;
        case RP_LORA:
            _loraApp.onExit(_hw);
            Serial.println("[PROC] LORA wait OFF");
            break;
        case RP_RADIO:
            _rfScanApp.onExit(_hw);
            _hw.setLoraPower(false);
            Serial.println("[PROC] RADIO RX OFF");
            break;
        case RP_GPS:
            _hw.setGpsPower(false);
            Serial.println("[PROC] GPS OFF");
            break;
        case RP_IMU:
            _hw.setSensorPower(false);
            Serial.println("[PROC] IMU OFF");
            break;
        default:
            break;
    }
}

void WatchUI::startRadioProcess(uint8_t idx) {
    // ON only re-allows the radio. Restart it if the matching app is open now.
    switch (idx) {
        case RP_BLE:
            if (_screen == Screen::APP_AI) _aiApp.resumeBleIfAllowed();
            break;
        case RP_WIFI:
            if (_screen == Screen::APP_WIFI) _wifiApp.ensureOnAndScan();
            break;
        case RP_SOFTAP:
            break; // SoftAP starts only from NOTES AP tap
        case RP_ESPNOW:
            if (_screen == Screen::APP_CHAT) {
                SdManager::instance().releaseForRadio(_hw);
                _chatApp.onEnter(_hw);
            } else if (_screen == Screen::APP_ESP) {
                SdManager::instance().releaseForRadio(_hw);
                _espApp.onEnter(_hw, _themes);
            }
            break;
        case RP_LORA:
            if (_screen == Screen::APP_LORA) _loraApp.onEnter(_hw);
            break;
        case RP_RADIO:
            if (_screen == Screen::APP_RFSCAN) _rfScanApp.onEnter(_hw);
            break;
        case RP_GPS:
            break; // GPS starts only when an app asks
        case RP_IMU:
            break;
        default:
            break;
    }
}

void WatchUI::applyRadioAllowFlags() {
    _aiApp.setBleWaitAllowed(radioAllowed(RP_BLE));
    _wifiApp.setStaAllowed(radioAllowed(RP_WIFI));
    _notesApp.setSoftApAllowed(radioAllowed(RP_SOFTAP));
    _chatApp.setRadioAllowed(radioAllowed(RP_ESPNOW));
    _espApp.setRadioAllowed(radioAllowed(RP_ESPNOW));
    _loraApp.setRadioAllowed(radioAllowed(RP_LORA));
    _rfScanApp.setRadioAllowed(radioAllowed(RP_RADIO));
}

void WatchUI::enforceDisabledRadios() {
    for (uint8_t i = 0; i < RP_COUNT; ++i) {
        if (!radioAllowed(i) && radioLive(i)) {
            stopRadioProcess(i);
        }
    }
}

void WatchUI::hideScreenOnly() {
    if (_hw.isScreenAsleep() || _hw.isScreenHidden()) return;
    Serial.println("[UI] DOWN: hide screen only (app state kept)");
    _hw.hideScreen();
}

void WatchUI::showHiddenScreen() {
    if (!_hw.isScreenHidden()) return;
    _hw.showScreen(_themes.brightness());
    resetInactivityTimer();
    _dirty = true;
    _hw.consumeTouchUntilRelease(220);
}

void WatchUI::enterIdlePower() {
    // Aggressive idle: stop every heavy radio/peripheral except RTC timekeeping.
    // Deep sleep would wipe RAM (breaking AI chat resume) — stay in light idle
    // with radios soft-stopped + CPU downclocked instead.
    Serial.println("[PWR] enterIdlePower (radios + heavy work OFF, RTC kept)");
    _chatSuspendedForSleep = false;
    _espSuspendedForSleep = false;
    _rfSuspendedForSleep = false;

    _aiApp.onDisplaySleep();
    _wifiApp.suspendForSleep();

    if (_screen == Screen::APP_CHAT) {
        _chatApp.onExit(_hw);
        _chatSuspendedForSleep = true;
        Serial.println("[PWR] sleep: CHAT ESP-NOW stopped");
    }
    if (_screen == Screen::APP_ESP) {
        _espApp.onExit(_hw, _themes);
        _espSuspendedForSleep = true;
        Serial.println("[PWR] sleep: ESP remote stopped");
    }
    if (_screen == Screen::APP_RFSCAN) {
        _rfScanApp.onExit(_hw);
        _rfSuspendedForSleep = true;
    }
    if (_loraApp.isRadioActive() || _hw.isLoraPowered() || _screen == Screen::APP_LORA) {
        _loraApp.onExit(_hw);
    }

    // Drop SD rail + SPI while panel sleeps (ALDO1 + bus ownership).
    SdManager::instance().releaseForRadio(_hw);
    // Belt-and-suspenders: force Wi-Fi controller fully off (STA/AP leftovers).
    WiFi.persistent(false);
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_OFF);
    esp_wifi_stop();
    _hw.setGpsPower(false);
    _hw.setSensorPower(false);
    _hw.setLoraPower(false);
    _hw.setHapticStandby();

    _savedCpuMhz = getCpuFrequencyMhz();
    if (_savedCpuMhz > 40) {
        setCpuFrequencyMhz(40);
        Serial.printf("[PWR] CPU %u -> 40 MHz for sleep\n",
                      static_cast<unsigned>(_savedCpuMhz));
    }
}

void WatchUI::leaveIdlePower() {
    Serial.println("[PWR] leaveIdlePower (restore CPU + radios as needed)");
    if (_savedCpuMhz >= 80) {
        setCpuFrequencyMhz(_savedCpuMhz);
        Serial.printf("[PWR] CPU restored %u MHz\n",
                      static_cast<unsigned>(_savedCpuMhz));
        _savedCpuMhz = 0;
    }

    // BLE only if the user was in the AI app and BLE is allowed.
    if (radioAllowed(RP_BLE)) {
        _aiApp.onDisplayWake();
    }

    // Transparent app radio restore — user stays on the same screen/chat.
    if (_chatSuspendedForSleep && _screen == Screen::APP_CHAT && radioAllowed(RP_ESPNOW)) {
        SdManager::instance().releaseForRadio(_hw);
        delay(40);
        yield();
        _chatApp.onEnter(_hw);
        Serial.println("[PWR] wake: CHAT radio restored");
    }
    _chatSuspendedForSleep = false;

    if (_espSuspendedForSleep && _screen == Screen::APP_ESP && radioAllowed(RP_ESPNOW)) {
        SdManager::instance().releaseForRadio(_hw);
        delay(30);
        _espApp.onEnter(_hw, _themes);
        Serial.println("[PWR] wake: ESP radio restored");
    }
    _espSuspendedForSleep = false;

    if (_rfSuspendedForSleep && _screen == Screen::APP_RFSCAN && radioAllowed(RP_RADIO)) {
        SdManager::instance().releaseForRadio(_hw);
        _rfScanApp.onEnter(_hw);
        Serial.println("[PWR] wake: RFSCAN restored");
    }
    _rfSuspendedForSleep = false;

    _dirty = true;
}

void WatchUI::switchScreen(Screen next) {
    if (_screen != next) {
        // Clean exit hooks
        if (_screen == Screen::APP_AI) {
            _aiApp.onExit();
        } else if (_screen == Screen::APP_WIFI) {
            _wifiApp.onExit();
        } else if (_screen == Screen::APP_NOTES) {
            _notesApp.onExit(_hw);
        } else if (_screen == Screen::APP_CHAT) {
            _chatApp.onExit(_hw);
        } else if (_screen == Screen::APP_ESP) {
            _espApp.onExit(_hw, _themes);
        } else if (_screen == Screen::APP_LORA) {
            _loraApp.onExit(_hw);
        } else if (_screen == Screen::APP_RFSCAN) {
            _rfScanApp.onExit(_hw);
        }

        _screen = next;
        _draggingSlider = false;

        // Clean entry hooks
        if (next == Screen::DATETIME) {
            _editTime = _hw.getTime();
        } else if (next == Screen::SD_MEMORY) {
            SdManager::instance().requestMount(_hw);
        } else if (next == Screen::APP_WIFI) {
            _aiApp.stopAllRadios();
            SdManager::instance().releaseForRadio(_hw);
            _wifiApp.onEnter();
        } else if (next == Screen::APP_CHAT) {
            // SoftAP/BLE + shared SPI SD must be fully down before ESP-NOW.
            _aiApp.stopAllRadios();
            SdManager::instance().releaseForRadio(_hw);
            delay(40);
            yield();
            _chatApp.onEnter(_hw);
        } else if (next == Screen::APP_ESP) {
            _aiApp.stopAllRadios();
            SdManager::instance().releaseForRadio(_hw);
            delay(30);
            _espApp.onEnter(_hw, _themes);
        } else if (next == Screen::APP_LORA) {
            _aiApp.stopAllRadios();
            SdManager::instance().releaseForRadio(_hw);
            _loraApp.onEnter(_hw);
        } else if (next == Screen::APP_RFSCAN) {
            _aiApp.stopAllRadios();
            SdManager::instance().releaseForRadio(_hw);
            _rfScanApp.onEnter(_hw);
        } else if (next == Screen::APP_NOTES) {
            _aiApp.stopAllRadios();
            _notesApp.onEnter(_hw);
        } else if (next == Screen::APP_AI) {
            _aiApp.onEnter(_hw);
        }

        _hw.consumeTouchUntilRelease(200);
        resetInactivityTimer();
        _dirty = true;
        Serial.printf("[UI] Screen -> %s\n", screenName(next));
    }
}

void WatchUI::update() {
    _hw.update();
    applyRadioAllowFlags();

    const bool screenAsleep = _hw.isScreenAsleep();
    if (screenAsleep && !_wasScreenAsleep) {
        enterIdlePower();
    } else if (!screenAsleep && _wasScreenAsleep) {
        leaveIdlePower();
    }
    _wasScreenAsleep = screenAsleep;

    // Background updates (strictly non-blocking). Skip radio pumps while asleep.
    if (!screenAsleep) {
        if (_wifiApp.update(_hw, _themes) && _screen == Screen::APP_WIFI) {
            _dirty = true;
        }
        if (_screen == Screen::APP_CHAT && _chatApp.update(_hw)) {
            _dirty = true;
        }
        if (_screen == Screen::APP_ESP) {
            bool espWakeReq = false;
            if (_espApp.update(_hw, _themes, espWakeReq)) {
                _dirty = true;
            }
            if (espWakeReq) {
                resetInactivityTimer();
                if (_hw.isScreenAsleep()) {
                    _hw.wakeScreen(_espApp.isTorchActive() ? 255 : _themes.brightness());
                }
                _dirty = true;
            }
        }
        if (_screen == Screen::APP_LORA && _loraApp.update(_hw)) {
            _dirty = true;
        }
        if (_screen == Screen::APP_RFSCAN && _rfScanApp.update(_hw)) {
            _dirty = true;
        }
        if (_screen == Screen::APP_NOTES) {
            _notesApp.update(_hw);
            if (_notesApp.isDirty()) {
                _notesApp.clearDirty();
                _dirty = true;
            }
        }
        // BLE runs only during an AI session (app open). Sleep already soft-stops the radio.
        if (_aiApp.aiSessionActive() && _aiApp.bleRunning()) {
            if (_aiApp.update() && _screen == Screen::APP_AI) {
                _dirty = true;
            }
        }
        enforceDisabledRadios();
    }

    // Outer DOWN / user button (GPIO0): hide or show the panel only.
    if (_hw.consumeDownButton()) {
        resetInactivityTimer();
        if (_hw.isScreenAsleep()) {
            _hw.wakeScreen(_themes.brightness());
            _dirty = true;
            return;
        }
        if (_hw.isScreenHidden()) {
            showHiddenScreen();
        } else {
            hideScreenOnly();
        }
        return;
    }

    // Outer PWR short press: wake, or back / watchface full sleep (unchanged).
    if (_hw.consumePwrButton()) {
        resetInactivityTimer();
        if (_hw.isScreenAsleep()) {
            _hw.wakeScreen(_themes.brightness());
            _dirty = true;
            return;
        }
        if (_hw.isScreenHidden()) {
            showHiddenScreen();
            return;
        }
        if (_screen == Screen::APPS_GRID) {
            switchScreen(Screen::WATCHFACE);
        } else if (isSettingsSubScreen(_screen)) {
            switchScreen(Screen::SETTINGS_MENU);
        } else if (_screen != Screen::WATCHFACE) {
            switchScreen(Screen::APPS_GRID);
        } else {
            _hw.sleepScreen();
            return;
        }
    }

    // Poll touch gestures
    TouchEvent ev;
    bool hadTouchEvent = false;
    if (_hw.pollTouch(ev)) {
        hadTouchEvent = true;
        resetInactivityTimer();
        if (_hw.isScreenAsleep()) {
            if (ev.type == GestureType::TAP || ev.type == GestureType::SWIPE_UP || ev.type == GestureType::SWIPE_DOWN) {
                _hw.wakeScreen(_themes.brightness());
                _hw.consumeTouchUntilRelease(220);
                _dirty = true;
            }
            return;
        }
        if (_hw.isScreenHidden()) {
            if (ev.type == GestureType::TAP || ev.type == GestureType::SWIPE_UP ||
                ev.type == GestureType::SWIPE_DOWN || ev.type == GestureType::SWIPE_LEFT ||
                ev.type == GestureType::SWIPE_RIGHT) {
                showHiddenScreen();
            }
            return;
        }
        handleTouch(ev);
        enforceDisabledRadios();
    }

    // Hidden panel: keep apps/radios running. Auto-sleep stays paused so work is not cut.
    if (_hw.isScreenHidden()) {
        return;
    }

    // Auto-sleep timeout (skip while NOTES portal or ESP remote torch active)
    if (!_hw.isScreenAsleep()) {
        uint16_t timeoutSec = _themes.sleepTimeoutSec();
        bool keepAwake = (_screen == Screen::APP_NOTES && _notesApp.isPortalRunning()) ||
                         (_screen == Screen::APP_ESP && _espApp.isTorchActive());
        if (timeoutSec > 0 && !keepAwake && !hadTouchEvent && !_hw.isTouching() && !_dirty) {
            const uint32_t checkNow = millis();
            const int32_t idleMs = static_cast<int32_t>(checkNow - _lastActMs);
            if (idleMs >= static_cast<int32_t>(timeoutSec) * 1000) {
                Serial.printf("[PWR] Auto-sleep (%ld ms idle)\n", static_cast<long>(idleMs));
                _hw.sleepScreen();
                return;
            }
        }
    } else {
        return;
    }

    // Periodic refresh for watchface & live status screens
    const uint32_t renderNow = millis();
    if (_screen == Screen::WATCHFACE) {
        WatchTime wt = _hw.getTime();
        if (wt.second != _lastSecond) {
            _lastSecond = wt.second;
            _dirty = true;
        }
    } else if (_screen == Screen::SD_MEMORY) {
        if (SdManager::instance().pump(_hw)) {
            _dirty = true;
        }
        // Refresh DET / capacity widgets while this screen is open
        static uint32_t s_sdUiMs = 0;
        uint32_t nowUi = millis();
        if (nowUi - s_sdUiMs >= 800) {
            s_sdUiMs = nowUi;
            _dirty = true;
        }
    } else if (_screen == Screen::SYSTEM || _screen == Screen::SETTINGS_MENU ||
               _screen == Screen::APPS_GRID || _screen == Screen::PROCESSES) {
        if (static_cast<int32_t>(renderNow - _lastRenderMs) >= 1000) {
            _dirty = true;
        }
    }

    if (_dirty) {
        _dirty = false;
        _lastRenderMs = renderNow;
        render();
    }
}

void WatchUI::handleTouch(const TouchEvent &ev) {
    switch (_screen) {
        case Screen::WATCHFACE:     handleWatchfaceTouch(ev);     break;
        case Screen::APPS_GRID:     handleAppsGridTouch(ev);      break;
        case Screen::SETTINGS_MENU: handleSettingsMenuTouch(ev);  break;
        case Screen::THEME:         handleThemeTouch(ev);         break;
        case Screen::DISPLAY_PWR:   handleDisplayPwrTouch(ev);    break;
        case Screen::DATETIME:      handleDateTimeTouch(ev);      break;
        case Screen::SYSTEM:        handleSystemTouch(ev);        break;
        case Screen::SD_MEMORY:     handleSdMemoryTouch(ev);      break;
        case Screen::PROCESSES:     handleProcessesTouch(ev);     break;
        case Screen::APP_CALC:
            if (_calcApp.handleTouch(ev, _hw)) switchScreen(Screen::APPS_GRID);
            else _dirty = true;
            break;
        case Screen::APP_WIFI:
            if (_wifiApp.handleTouch(ev, _hw, _themes)) switchScreen(Screen::APPS_GRID);
            else _dirty = true;
            break;
        case Screen::APP_CHAT:
            if (_chatApp.handleTouch(ev, _hw)) switchScreen(Screen::APPS_GRID);
            else _dirty = true;
            break;
        case Screen::APP_LORA:
            if (_loraApp.handleTouch(ev, _hw)) switchScreen(Screen::APPS_GRID);
            else _dirty = true;
            break;
        case Screen::APP_RFSCAN:
            if (_rfScanApp.handleTouch(ev, _hw)) switchScreen(Screen::APPS_GRID);
            else _dirty = true;
            break;
        case Screen::APP_NOTES:
            if (!_notesApp.isFullScreenView() &&
                ((ev.type == GestureType::TAP && ev.x < 104 && ev.y < 68) ||
                 (ev.type == GestureType::SWIPE_RIGHT && !_notesApp.isPortalRunning()))) {
                switchScreen(Screen::APPS_GRID);
            } else {
                _notesApp.handleTouch(ev, _hw);
                _dirty = true;
            }
            break;
        case Screen::APP_ESP:
            if (_espApp.handleTouch(ev, _hw, _themes)) switchScreen(Screen::APPS_GRID);
            else _dirty = true;
            break;
        case Screen::APP_AI:
            // AI BLE phone bridge. SoftAP CGB-WATCH is Notes photos only.
            if (_aiApp.handleTouch(ev)) {
                switchScreen(Screen::APPS_GRID);
            } else {
                _dirty = true;
            }
            break;
    }
}

void WatchUI::handleWatchfaceTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_UP || ev.type == GestureType::SWIPE_DOWN) {
        _gridOpenedBySwipeUp = (ev.type == GestureType::SWIPE_UP);
        switchScreen(Screen::APPS_GRID);
        return;
    }
    if (ev.type == GestureType::TAP) {
        if (ev.y < 52 || ev.y > 446) {
            _gridOpenedBySwipeUp = (ev.y > 446);
            switchScreen(Screen::APPS_GRID);
        }
    }
}

void WatchUI::handleAppsGridTouch(const TouchEvent &ev) {
    const bool reverseSwipe = (_gridOpenedBySwipeUp && ev.type == GestureType::SWIPE_DOWN) ||
                              (!_gridOpenedBySwipeUp && ev.type == GestureType::SWIPE_UP);
    if (reverseSwipe || ev.type == GestureType::SWIPE_RIGHT) {
        switchScreen(Screen::WATCHFACE);
        return;
    }

    if (ev.type != GestureType::TAP) return;

    Rect backBtn = {12, 16, 110, 56};
    if (backBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::WATCHFACE);
        return;
    }

    for (int i = 0; i < kLauncherItemCount; ++i) {
        int col = i % kGridCols;
        int row = i / kGridCols;
        if (row >= kGridRows) break;
        int tx = kGridStartX + col * (kGridTileSize + kGridGapX);
        int ty = kGridStartY + row * kGridRowPitch;
        Rect hit = {tx - 4, ty - 4, kGridTileSize + 8, kGridTileSize + 24};
        if (hit.contains(ev.x, ev.y)) {
            switchScreen(kLauncherItems[i].target);
            return;
        }
    }
}

void WatchUI::handleSettingsMenuTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        switchScreen(Screen::APPS_GRID);
        return;
    }
    if (ev.type != GestureType::TAP) return;

    Rect backBtn = {12, 16, 110, 56};
    if (backBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::APPS_GRID);
        return;
    }

    const int cardX  = 24;
    const int cardW  = 362;
    const int cardH  = 58;
    const int gapY   = 6;
    const int startY = 84;

    for (int i = 0; i < 6; ++i) {
        Rect card = {cardX, startY + i * (cardH + gapY), cardW, cardH};
        if (card.contains(ev.x, ev.y)) {
            switch (i) {
                case 0: switchScreen(Screen::THEME);       break;
                case 1: switchScreen(Screen::DISPLAY_PWR); break;
                case 2: switchScreen(Screen::DATETIME);    break;
                case 3: switchScreen(Screen::SD_MEMORY);   break;
                case 4: switchScreen(Screen::PROCESSES);   break;
                case 5: switchScreen(Screen::SYSTEM);      break;
            }
            return;
        }
    }
}

void WatchUI::handleThemeTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }
    if (ev.type != GestureType::TAP) return;

    Rect backBtn = {12, 16, 110, 56};
    if (backBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }

    Rect monoCard = {24, 96, 362, 74};
    if (monoCard.contains(ev.x, ev.y)) {
        _themes.setTheme(0);
        _dirty = true;
        return;
    }

    const int colW   = 174;
    const int rowH   = 88;
    const int gapX   = 14;
    const int gapY   = 14;
    const int startX = 24;
    const int startY = 186;

    for (uint8_t idx = 1; idx < ThemeManager::THEME_COUNT; ++idx) {
        int cell = idx - 1;
        int col  = cell % 2;
        int row  = cell / 2;
        Rect tile = {startX + col * (colW + gapX), startY + row * (rowH + gapY), colW, rowH};
        if (tile.contains(ev.x, ev.y)) {
            _themes.setTheme(idx);
            _dirty = true;
            return;
        }
    }
}

void WatchUI::applyBrightnessFromSliderX(int touchX) {
    const int trackX = 86;
    const int trackW = 238;
    int clamped = touchX;
    if (clamped < trackX) clamped = trackX;
    if (clamped > trackX + trackW) clamped = trackX + trackW;
    uint8_t lvl = static_cast<uint8_t>(30 + ((clamped - trackX) * (255 - 30)) / trackW);
    _themes.setBrightness(lvl);
    _hw.display().setBrightness(lvl);
    _dirty = true;
}

void WatchUI::handleDisplayPwrTouch(const TouchEvent &ev) {
    Rect sliderZone = {82, 134, 246, 56};

    if (ev.type == GestureType::DRAG) {
        if (sliderZone.contains(ev.startX, ev.startY) || _draggingSlider) {
            _draggingSlider = true;
            applyBrightnessFromSliderX(ev.x);
        }
        return;
    }
    if (ev.type == GestureType::RELEASE) {
        _draggingSlider = false;
        return;
    }
    if (ev.type == GestureType::SWIPE_RIGHT && !_draggingSlider) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }
    if (ev.type != GestureType::TAP) return;

    Rect backBtn = {12, 16, 110, 56};
    if (backBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }

    Rect btnMinus = {24, 138, 52, 48};
    Rect btnPlus  = {334, 138, 52, 48};
    if (btnMinus.contains(ev.x, ev.y)) {
        int b = static_cast<int>(_themes.brightness()) - 25;
        if (b < 30) b = 30;
        _themes.setBrightness(static_cast<uint8_t>(b));
        _hw.display().setBrightness(_themes.brightness());
        _dirty = true;
        return;
    }
    if (btnPlus.contains(ev.x, ev.y)) {
        int b = static_cast<int>(_themes.brightness()) + 25;
        if (b > 255) b = 255;
        _themes.setBrightness(static_cast<uint8_t>(b));
        _hw.display().setBrightness(_themes.brightness());
        _dirty = true;
        return;
    }
    if (sliderZone.contains(ev.x, ev.y)) {
        applyBrightnessFromSliderX(ev.x);
        return;
    }

    const int pillW      = 66;
    const int pillGap    = 8;
    const int pillStartX = 24;
    for (int i = 0; i < 5; ++i) {
        Rect pill = {pillStartX + i * (pillW + pillGap), 266, pillW, 54};
        if (pill.contains(ev.x, ev.y)) {
            _themes.setSleepTimeoutSec(kSleepOptions[i]);
            _dirty = true;
            return;
        }
    }

    Rect hapticCard = {24, 362, 362, 70};
    if (hapticCard.contains(ev.x, ev.y)) {
        bool next = !_themes.hapticsEnabled();
        _themes.setHapticsEnabled(next);
        _hw.setHapticsEnabled(next);
        _dirty = true;
        return;
    }
}

void WatchUI::handleDateTimeTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }
    if (ev.type != GestureType::TAP) return;

    Rect backBtn = {12, 16, 110, 56};
    if (backBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }

    const int startY = 94;
    const int rowH   = 56;
    const int gapY   = 8;

    for (int i = 0; i < 5; ++i) {
        int ry = startY + i * (rowH + gapY);
        Rect minusBtn = {184, ry, 58, rowH};
        Rect plusBtn  = {328, ry, 58, rowH};
        int delta = 0;
        if (minusBtn.contains(ev.x, ev.y)) delta = -1;
        else if (plusBtn.contains(ev.x, ev.y)) delta = +1;

        if (delta != 0) {
            switch (i) {
                case 0:
                    _editTime.hour = static_cast<uint8_t>((_editTime.hour + 24 + delta) % 24);
                    break;
                case 1:
                    _editTime.minute = static_cast<uint8_t>((_editTime.minute + 60 + delta) % 60);
                    break;
                case 2: {
                    uint8_t maxD = daysInMonthHelper(_editTime.year, _editTime.month);
                    int d = static_cast<int>(_editTime.day) + delta;
                    if (d < 1) d = maxD;
                    if (d > maxD) d = 1;
                    _editTime.day = static_cast<uint8_t>(d);
                    break;
                }
                case 3: {
                    int m = static_cast<int>(_editTime.month) + delta;
                    if (m < 1) m = 12;
                    if (m > 12) m = 1;
                    _editTime.month = static_cast<uint8_t>(m);
                    uint8_t maxD = daysInMonthHelper(_editTime.year, _editTime.month);
                    if (_editTime.day > maxD) _editTime.day = maxD;
                    break;
                }
                case 4: {
                    int y = static_cast<int>(_editTime.year) + delta;
                    if (y < 2024) y = 2024;
                    if (y > 2050) y = 2050;
                    _editTime.year = static_cast<uint16_t>(y);
                    break;
                }
            }
            _dirty = true;
            return;
        }
    }

    Rect saveBtn = {24, 424, 362, 58};
    if (saveBtn.contains(ev.x, ev.y)) {
        _editTime.second = 0;
        _hw.setTime(_editTime);
        switchScreen(Screen::WATCHFACE);
        return;
    }
}

void WatchUI::handleSystemTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }
    if (ev.type != GestureType::TAP) return;

    Rect backBtn = {12, 16, 110, 56};
    if (backBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }

    Rect sdBtn = {24, 318, 362, 52};
    if (sdBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::SD_MEMORY);
        return;
    }

    Rect replayBtn = {24, 384, 174, 86};
    if (replayBtn.contains(ev.x, ev.y)) {
        BootAnimation::play(_hw, _themes);
        resetInactivityTimer();
        switchScreen(Screen::WATCHFACE);
        return;
    }

    Rect rebootBtn = {212, 384, 174, 86};
    if (rebootBtn.contains(ev.x, ev.y)) {
        delay(80);
        ESP.restart();
    }
}

void WatchUI::handleSdMemoryTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }
    if (ev.type != GestureType::TAP) return;

    Rect backBtn = {12, 16, 110, 56};
    if (backBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }

    SdManager &sd = SdManager::instance();

    // REFRESH — remount + recount
    Rect refreshBtn = {24, 424, 174, 58};
    if (refreshBtn.contains(ev.x, ev.y)) {
        sd.releaseForRadio(_hw);
        sd.requestMount(_hw);
        _dirty = true;
        return;
    }

    // NOTES — jump to cheat sheets
    Rect notesBtn = {212, 424, 174, 58};
    if (notesBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::APP_NOTES);
        return;
    }
}

void WatchUI::handleProcessesTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }
    if (ev.type != GestureType::TAP) return;

    Rect backBtn = {12, 16, 110, 56};
    if (backBtn.contains(ev.x, ev.y)) {
        switchScreen(Screen::SETTINGS_MENU);
        return;
    }

    const int rowX = 24;
    const int rowW = 362;
    const int rowH = 46;
    const int gapY = 4;
    const int startY = 84;
    for (int i = 0; i < 8; ++i) {
        Rect row = {rowX, startY + i * (rowH + gapY), rowW, rowH};
        if (!row.contains(ev.x, ev.y)) continue;
        bool on = _themes.processEnabled(static_cast<uint8_t>(i));
        _themes.setProcessEnabled(static_cast<uint8_t>(i), !on);
        applyRadioAllowFlags();
        if (on) {
            stopRadioProcess(static_cast<uint8_t>(i));
        } else {
            startRadioProcess(static_cast<uint8_t>(i));
        }
        _dirty = true;
        return;
    }
}

void WatchUI::render() {
    DisplayCO5300 &disp = _hw.display();
    Canvas c(disp.frameBuffer(), disp.width(), disp.height());

    if (_screen == Screen::APP_ESP && _espApp.isTorchActive()) {
        _espApp.render(c, _themes.current());
        disp.present(true);
        return;
    }

    c.clear(0x0000);
    CgbBrand::drawHudBackground(c, _themes.current(), 210);

    const ColorTheme &theme = _themes.current();
    const WatchTime wt = _hw.getTime();
    char timeHdr[8];
    snprintf(timeHdr, sizeof(timeHdr), "%02u:%02u", wt.hour, wt.minute);

    switch (_screen) {
        case Screen::WATCHFACE:     renderWatchface(c);     break;
        case Screen::APPS_GRID:     renderAppsGrid(c);      break;
        case Screen::SETTINGS_MENU: renderSettingsMenu(c);  break;
        case Screen::THEME:         renderTheme(c);         break;
        case Screen::DISPLAY_PWR:   renderDisplayPwr(c);    break;
        case Screen::DATETIME:      renderDateTime(c);      break;
        case Screen::SYSTEM:        renderSystem(c);        break;
        case Screen::SD_MEMORY:     renderSdMemory(c);      break;
        case Screen::PROCESSES:     renderProcesses(c);     break;
        case Screen::APP_CALC:
            _calcApp.render(c, theme);
            break;
        case Screen::APP_WIFI:
            if (!_wifiApp.isOverlayOpen()) {
                drawHeader(c, "WI-FI", timeHdr);
            }
            _wifiApp.render(c, theme, _themes);
            break;
        case Screen::APP_CHAT:
            _chatApp.render(c, theme);
            break;
        case Screen::APP_LORA:
            if (!_loraApp.isKeyboardOpen()) {
                drawHeader(c, "LORA", timeHdr);
            }
            _loraApp.render(c, theme);
            break;
        case Screen::APP_RFSCAN:
            drawHeader(c, "RADIO", timeHdr);
            _rfScanApp.render(c, theme);
            break;
        case Screen::APP_NOTES:
            if (!_notesApp.isFullScreenView()) {
                drawHeader(c, "NOTES", _notesApp.storageBadge());
            }
            _notesApp.render(c, theme);
            break;
        case Screen::APP_ESP:
            _espApp.render(c, theme);
            break;
        case Screen::APP_AI:
            _aiApp.render(c, theme);
            break;
    }

    disp.present(true);
}

void WatchUI::drawHeader(Canvas &c, const char *title, const char *rightText) {
    const ColorTheme &theme = _themes.current();
    uint16_t cPrimary = Canvas::rgb(theme.primary);
    uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 130);
    uint16_t cSurface = Canvas::rgbScaled(theme.primary, 22);
    uint16_t cDim     = Canvas::rgbScaled(theme.primary, 150);

    c.fillChamferRect(24, 24, 78, 42, 9, cSurface);
    c.drawChamferRect(24, 24, 78, 42, 9, 2, cBorder);
    c.drawChevron(43, 45, 7, 10, -2, 2, cPrimary);
    c.drawText(56, 38, "ESC", 2, cPrimary, 1);

    c.drawText(114, 36, title, 3, cPrimary, 1);

    if (rightText) {
        c.drawTextRight(386, 38, rightText, 2, cDim, 1);
    }

    c.drawHLine(24, 78, 362, Canvas::rgbScaled(theme.primary, 55));
    c.fillRect(24, 77, 46, 3, cPrimary);
}

void WatchUI::drawBatteryWidget(Canvas &c, int rightX, int y, const BatteryInfo &batt) {
    const ColorTheme &theme = _themes.current();
    uint16_t cPrimary = Canvas::rgb(theme.primary);
    uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    uint16_t cDim     = Canvas::rgbScaled(theme.primary, 70);

    const int bw = 40;
    const int bh = 20;
    const int bx = rightX - bw - 4;
    const int by = y;

    c.drawChamferRect(bx, by, bw, bh, 4, 2, cPrimary);
    c.fillRect(bx + bw, by + 5, 4, bh - 10, cPrimary);

    int pct = batt.percent;
    if (pct >= 0) {
        int fillW = ((bw - 8) * pct) / 100;
        if (fillW < 2 && pct > 0) fillW = 2;
        uint16_t fillCol = (pct <= 15 && !batt.charging) ? Canvas::rgb(255, 50, 60) : cPrimary;
        c.fillRect(bx + 4, by + 4, fillW, bh - 8, fillCol);
    } else {
        c.fillRect(bx + 4, by + 4, bw - 8, bh - 8, cDim);
    }

    char buf[16];
    if (batt.percent >= 0) {
        snprintf(buf, sizeof(buf), batt.charging ? "+%d%%" : "%d%%", batt.percent);
    } else {
        snprintf(buf, sizeof(buf), batt.vbusPresent ? "USB" : "--%%");
    }
    c.drawTextRight(bx - 10, by + 3, buf, 2, batt.charging ? cPrimary : cMid, 1);
}

void WatchUI::drawLauncherIcon(Canvas &c, IconId icon, int cx, int cy, int r, uint16_t fg, uint16_t bg) {
    switch (icon) {
        case IconId::SETTINGS_GEAR: {
            const float fcx = static_cast<float>(cx);
            const float fcy = static_cast<float>(cy);
            const float rOuter = static_cast<float>(r);
            const float rBody  = rOuter * 0.74f;
            const float toothHalfW = rOuter * 0.16f;
            const float kPi = 3.14159265f;
            for (int i = 0; i < 8; ++i) {
                float a = i * (kPi * 0.25f);
                float ca = cosf(a), sa = sinf(a);
                float px = -sa, py = ca;
                float r0 = rBody - 2.0f, r1 = rOuter;
                float w0 = toothHalfW * 1.15f, w1 = toothHalfW * 0.78f;
                PointF tooth[4] = {
                    {fcx + ca * r0 - px * w0, fcy + sa * r0 - py * w0},
                    {fcx + ca * r0 + px * w0, fcy + sa * r0 + py * w0},
                    {fcx + ca * r1 + px * w1, fcy + sa * r1 + py * w1},
                    {fcx + ca * r1 - px * w1, fcy + sa * r1 - py * w1},
                };
                c.fillPolygon(tooth, 4, fg);
            }
            c.fillCircle(cx, cy, static_cast<int>(rBody + 0.5f), fg);
            c.fillCircle(cx, cy, static_cast<int>(rOuter * 0.42f), bg);
            c.fillCircle(cx, cy, static_cast<int>(rOuter * 0.19f), fg);
            break;
        }
        case IconId::CALC_GRID: {
            // Minimalist 2x2 geometric math symbols (+, -, x, =)
            int s = 20;
            c.drawChamferRect(cx - s - 2, cy - s - 2, s * 2 + 4, s * 2 + 4, 6, 2, fg);
            c.drawVLine(cx, cy - s, s * 2, fg);
            c.drawHLine(cx - s, cy, s * 2, fg);
            // '+' top-left
            c.fillRect(cx - 14, cy - 11, 8, 2, fg);
            c.fillRect(cx - 11, cy - 14, 2, 8, fg);
            // '-' top-right
            c.fillRect(cx + 6, cy - 11, 8, 2, fg);
            // 'x' bottom-left
            c.drawThickLine(cx - 14, cy + 7, cx - 7, cy + 14, 2, fg);
            c.drawThickLine(cx - 7, cy + 7, cx - 14, cy + 14, 2, fg);
            // '=' bottom-right
            c.fillRect(cx + 6, cy + 8, 8, 2, fg);
            c.fillRect(cx + 6, cy + 13, 8, 2, fg);
            break;
        }
        case IconId::WIFI_WAVE: {
            // Crisp geometric 3-tier angular cyber Wi-Fi arcs + node
            int by = cy + 14;
            c.fillCircle(cx, by, 4, fg);
            for (int tier = 1; tier <= 3; ++tier) {
                int w = tier * 9;
                int h = tier * 7;
                int yMid = by - tier * 7;
                c.drawThickLine(cx - w, yMid + 4, cx - w / 2, yMid - h / 3, 3, fg);
                c.drawThickLine(cx - w / 2, yMid - h / 3, cx + w / 2, yMid - h / 3, 3, fg);
                c.drawThickLine(cx + w / 2, yMid - h / 3, cx + w, yMid + 4, 3, fg);
            }
            break;
        }
        case IconId::CHAT_BUBBLE: {
            // Minimalist CGB chamfered speech bubble + geometric tail + 3 message dots
            c.drawChamferRect(cx - 20, cy - 18, 40, 28, 6, 3, fg);
            // Clean bottom-left speech tail
            c.fillRect(cx - 13, cy + 7, 10, 4, bg);
            PointF tail[3] = {
                {static_cast<float>(cx - 13), static_cast<float>(cy + 9)},
                {static_cast<float>(cx - 4),  static_cast<float>(cy + 9)},
                {static_cast<float>(cx - 16), static_cast<float>(cy + 21)},
            };
            c.fillPolygon(tail, 3, fg);
            // 3 crisp horizontal square dots inside bubble
            c.fillRect(cx - 10, cy - 6, 4, 4, fg);
            c.fillRect(cx - 2,  cy - 6, 4, 4, fg);
            c.fillRect(cx + 6,  cy - 6, 4, 4, fg);
            break;
        }
        case IconId::LORA_ANTENNA: {
            // Minimalist central antenna mast + symmetrical angled RF wave brackets
            c.fillRect(cx - 2, cy - 10, 4, 28, fg);
            c.fillRect(cx - 10, cy + 16, 20, 3, fg);
            c.fillCircle(cx, cy - 12, 4, fg);
            // Inner wave chevrons
            c.drawChevron(cx - 12, cy - 10, 8, 5, -2, 2, fg);
            c.drawChevron(cx + 12, cy - 10, 8, 5, +2, 2, fg);
            // Outer wave chevrons
            c.drawChevron(cx - 20, cy - 10, 14, 7, -2, 2, fg);
            c.drawChevron(cx + 20, cy - 10, 14, 7, +2, 2, fg);
            break;
        }
        case IconId::RF_SPECTRUM: {
            // Clean 5-bar spectrum analyzer icon on baseline
            static const int kH[5] = {12, 24, 36, 18, 28};
            int baseY = cy + 18;
            c.fillRect(cx - 22, baseY + 2, 44, 3, fg);
            for (int i = 0; i < 5; ++i) {
                int bx = cx - 20 + i * 9;
                c.fillRect(bx, baseY - kH[i], 6, kH[i], fg);
            }
            break;
        }
        case IconId::NOTES_DOC: {
            // Minimalist CGB document / cheat-sheet page with folded top-right chamfer + 3 text bars
            c.drawChamferRect(cx - 16, cy - 21, 32, 42, 6, 3, fg);
            c.fillRect(cx + 6, cy - 21, 10, 10, bg);
            c.drawThickLine(cx + 6, cy - 21, cx + 16, cy - 11, 3, fg);
            c.drawHLine(cx + 6, cy - 11, 10, fg);
            c.drawVLine(cx + 6, cy - 21, 10, fg);
            c.fillRect(cx - 10, cy - 5, 20, 3, fg);
            c.fillRect(cx - 10, cy + 3, 20, 3, fg);
            c.fillRect(cx - 10, cy + 11, 14, 3, fg);
            break;
        }
        case IconId::ESP_CHIP: {
            // Minimalist CGB microcontroller chip + side IC pins + top RF link arcs
            c.drawChamferRect(cx - 14, cy - 10, 28, 28, 5, 3, fg);
            c.fillRect(cx - 6, cy - 2, 12, 12, fg);
            // Left & right IC pins (3 per side)
            for (int p = -1; p <= 1; ++p) {
                int py = cy + 4 + p * 8;
                c.fillRect(cx - 21, py - 1, 7, 3, fg);
                c.fillRect(cx + 14, py - 1, 7, 3, fg);
            }
            // Crisp geometric RF wave chevrons above chip
            c.drawChevron(cx, cy - 16, 9, 4, -1, 2, fg);
            c.drawChevron(cx, cy - 22, 15, 6, -1, 2, fg);
            break;
        }
        case IconId::AI_SPARK: {
            // Compact 4-point spark (Google AI tile)
            c.fillRect(cx - 2, cy - 18, 4, 36, fg);
            c.fillRect(cx - 18, cy - 2, 36, 4, fg);
            c.drawThickLine(cx - 12, cy - 12, cx + 12, cy + 12, 3, fg);
            c.drawThickLine(cx + 12, cy - 12, cx - 12, cy + 12, 3, fg);
            c.fillRect(cx - 4, cy - 4, 8, 8, fg);
            break;
        }
    }
}

void WatchUI::renderWatchface(Canvas &c) {
    const ColorTheme &theme = _themes.current();
    const WatchTime wt      = _hw.getTime();
    const BatteryInfo batt  = _hw.getBatteryInfo();

    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t cFaint   = Canvas::rgbScaled(theme.primary, 36);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 18);

    const int cx = c.width() / 2;

    c.fillRect(cx - 22, 12, 44, 3, cDim);
    c.drawChevron(cx, 25, 9, 5, 1, 2, cDim);

    // Top HUD Row: Exact pixel-traced solid CGB Emblem on left, Battery on right
    CgbBrand::drawCgbLogo(c, 71.0f, 64.0f, 22.0f, theme.primary, 255);
    drawBatteryWidget(c, 384, 54, batt);

    c.drawHLine(28, 92, 354, cFaint);
    c.fillRect(28, 91, 56, 3, cDim);
    c.fillRect(344, 91, 38, 3, cDim);

    // Hero Time Display: Solid 45-deg octagonal CAD numerals (HH : MM)
    const float digitW   = 76.0f;
    const float digitH   = 132.0f;
    const float stroke   = 16.0f;
    const float innerGap = 11.0f;
    const float colonW   = 28.0f;
    const float totalW   = digitW * 4.0f + innerGap * 2.0f + colonW;
    const float startX   = (c.width() - totalW) * 0.5f;
    const float timeY    = 134.0f;

    int h1 = wt.hour / 10;
    int h2 = wt.hour % 10;
    int m1 = wt.minute / 10;
    int m2 = wt.minute % 10;

    c.drawCyberDigit(h1, startX,                                           timeY, digitW, digitH, stroke, cPrimary);
    c.drawCyberDigit(h2, startX + digitW + innerGap,                       timeY, digitW, digitH, stroke, cPrimary);
    c.drawCyberDigit(m1, startX + 2.0f * digitW + innerGap + colonW,       timeY, digitW, digitH, stroke, cPrimary);
    c.drawCyberDigit(m2, startX + 3.0f * digitW + 2.0f * innerGap + colonW, timeY, digitW, digitH, stroke, cPrimary);

    const int colonCx = static_cast<int>(startX + 2.0f * digitW + innerGap + colonW * 0.5f);
    uint16_t colonCol = (wt.second % 2 == 0) ? cPrimary : cDim;
    c.fillChamferRect(colonCx - 6, static_cast<int>(timeY) + 34, 12, 14, 3, colonCol);
    c.fillChamferRect(colonCx - 6, static_cast<int>(timeY) + 84, 12, 14, 3, colonCol);

    // 30-segment cyber seconds rail + chamfered :SS badge
    const int railX      = 32;
    const int railY      = 294;
    const int railW      = 274;
    const int segCount   = 30;
    const int segPitch   = railW / segCount;
    const int activeSegs = (wt.second + 1) / 2;
    for (int i = 0; i < segCount; ++i) {
        uint16_t sc = (i < activeSegs) ? cPrimary : cFaint;
        c.fillRect(railX + i * segPitch, railY + 6, segPitch - 3, 12, sc);
    }

    char secBuf[8];
    snprintf(secBuf, sizeof(secBuf), "%02u", wt.second);
    c.fillChamferRect(318, railY - 2, 60, 28, 6, cSurface);
    c.drawChamferRect(318, railY - 2, 60, 28, 6, 2, cDim);
    c.drawTextCentered(348, railY + 5, secBuf, 2, cPrimary, 2);

    // Date & Day Readout
    char dateBuf[32];
    const char *wdStr = kWeekdays[wt.weekday % 7];
    const char *moStr = (wt.month >= 1 && wt.month <= 12) ? kMonths[wt.month - 1] : "---";
    snprintf(dateBuf, sizeof(dateBuf), "%s // %02u %s %04u", wdStr, wt.day, moStr, wt.year);

    c.fillChamferRect(32, 342, 346, 46, 10, cSurface);
    c.drawChamferRect(32, 342, 346, 46, 10, 1, cDim);
    c.drawTextCentered(cx, 358, dateBuf, 2, cPrimary, 2);

    // Active radio/theme status micro-tag
    char statusTag[36];
    if (_wifiApp.isEnabled() || _hw.isGpsPowered() || _hw.isLoraPowered()) {
        snprintf(statusTag, sizeof(statusTag), "ACTIVE:%s%s%s",
                 _wifiApp.isEnabled() ? " WIFI" : "",
                 _hw.isGpsPowered() ? " GPS" : "",
                 _hw.isLoraPowered() ? " LORA" : "");
    } else {
        snprintf(statusTag, sizeof(statusTag), "MODE: %s", theme.shortName);
    }
    c.drawTextCentered(cx, 408, statusTag, 2, cMid, 1);

    c.drawChevron(cx, 464, 11, 6, -1, 2, cMid);
    c.drawTextCentered(cx, 476, "SWIPE FOR APPS", 1, cDim, 2);
    c.fillRect(cx - 26, 490, 52, 3, cDim);
}

void WatchUI::renderAppsGrid(Canvas &c) {
    const ColorTheme &theme = _themes.current();
    const WatchTime wt      = _hw.getTime();

    char timeHdr[8];
    snprintf(timeHdr, sizeof(timeHdr), "%02u:%02u", wt.hour, wt.minute);
    drawHeader(c, "FUNCTIONS", timeHdr);

    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 175);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 145);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 22);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 85);

    for (int i = 0; i < kLauncherItemCount; ++i) {
        const LauncherItem &item = kLauncherItems[i];
        int col = i % kGridCols;
        int row = i / kGridCols;
        int tx  = kGridStartX + col * (kGridTileSize + kGridGapX);
        int ty  = kGridStartY + row * kGridRowPitch;

        // Subtle live indicator dot on active radios/timer
        bool activeBadge = (item.target == Screen::APP_WIFI && _wifiApp.isEnabled()) ||
                           (item.target == Screen::APP_LORA && _hw.isLoraPowered()) ||
                           (item.target == Screen::APP_NOTES && _notesApp.isPortalRunning());

        c.fillChamferRect(tx, ty, kGridTileSize, kGridTileSize, 15, cSurface);
        c.drawChamferRect(tx, ty, kGridTileSize, kGridTileSize, 15, activeBadge ? 3 : 2, activeBadge ? cPrimary : cBorder);

        c.fillRect(tx + 28, ty + 7, kGridTileSize - 56, 3, activeBadge ? cPrimary : cBorder);

        drawLauncherIcon(c, item.icon,
                         tx + kGridTileSize / 2,
                         ty + kGridTileSize / 2 + 2,
                         26, cPrimary, cSurface);

        c.drawTextCentered(tx + kGridTileSize / 2, ty + kGridTileSize + 7,
                           item.label, 2, cMid, 1);
    }

    const int cx = c.width() / 2;
    c.drawTextCentered(cx, 480, _gridOpenedBySwipeUp ? "SWIPE DOWN FOR WATCH" : "SWIPE UP FOR WATCH", 1, cDim, 2);
}

void WatchUI::renderSettingsMenu(Canvas &c) {
    const ColorTheme &theme = _themes.current();
    const WatchTime wt      = _hw.getTime();
    const BatteryInfo batt  = _hw.getBatteryInfo();

    char timeHdr[8];
    snprintf(timeHdr, sizeof(timeHdr), "%02u:%02u", wt.hour, wt.minute);
    drawHeader(c, "SETTINGS", timeHdr);

    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 110);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    char sub1[40], sub2[40], sub3[40], sub4[40], sub5[40], subProc[40];
    snprintf(sub1, sizeof(sub1), "ACTIVE: %s", theme.name);

    int brightPct = ((static_cast<int>(_themes.brightness()) - 30) * 100) / (255 - 30);
    if (brightPct < 5) brightPct = 5;
    if (_themes.sleepTimeoutSec() == 0) {
        snprintf(sub2, sizeof(sub2), "BRIGHT %d%%  SLEEP OFF", brightPct);
    } else {
        snprintf(sub2, sizeof(sub2), "BRIGHT %d%%  SLEEP %uS", brightPct, _themes.sleepTimeoutSec());
    }
    snprintf(sub3, sizeof(sub3), "%02u:%02u  %02u.%02u.%04u",
             wt.hour, wt.minute, wt.day, wt.month, wt.year);

    SdManager &sd = SdManager::instance();
    if (sd.cardPresent(_hw)) {
        if (sd.isMounted()) {
            snprintf(sub4, sizeof(sub4), "%s  %.0f/%.0f MB",
                     sd.backendBadge(), sd.freeMB(), sd.totalMB());
        } else {
            snprintf(sub4, sizeof(sub4), "CARD IN  %s", sd.statusLabel());
        }
    } else {
        snprintf(sub4, sizeof(sub4), "NO CARD  FLASH OK");
    }

    if (batt.percent >= 0) {
        snprintf(sub5, sizeof(sub5), "BAT %d%% (%uMV)  REBOOT", batt.percent, batt.mv);
    } else {
        snprintf(sub5, sizeof(sub5), "INFO  REPLAY INTRO  REBOOT");
    }

    int liveCount = 0;
    for (uint8_t i = 0; i < RP_COUNT; ++i) {
        if (radioLive(i)) liveCount++;
    }
    snprintf(subProc, sizeof(subProc), "%d LIVE RADIOS  TOGGLE", liveCount);

    const char *titles[6] = {
        "COLOR THEME", "DISPLAY & POWER", "TIME & DATE",
        "SD MEMORY", "PROCESSES", "SYSTEM & INFO"
    };
    const char *subs[6] = {sub1, sub2, sub3, sub4, subProc, sub5};

    const int cardX  = 24;
    const int cardW  = 362;
    const int cardH  = 58;
    const int gapY   = 6;
    const int startY = 84;

    for (int i = 0; i < 6; ++i) {
        int cy = startY + i * (cardH + gapY);
        c.fillChamferRect(cardX, cy, cardW, cardH, 12, cSurface);
        c.drawChamferRect(cardX, cy, cardW, cardH, 12, 2, cBorder);

        c.fillRect(cardX + 12, cy + 12, 5, cardH - 24, cPrimary);
        c.drawText(cardX + 30, cy + 8, titles[i], 2, cPrimary, 1);
        c.drawText(cardX + 30, cy + 32, subs[i],   2, cMid,     1);

        if (i == 0) {
            c.fillChamferRect(cardX + cardW - 52, cy + 12, 22, 34, 5, cPrimary);
        }
        c.drawChevron(cardX + cardW - 18, cy + cardH / 2, 8, 6, 2, 2, cPrimary);
    }
}

void WatchUI::renderTheme(Canvas &c) {
    const ColorTheme &active = _themes.current();
    drawHeader(c, "COLOR THEME", active.shortName);

    const uint8_t curIdx = _themes.themeIndex();

    {
        const ColorTheme &t0 = _themes.themeAt(0);
        bool sel = (curIdx == 0);
        uint16_t swCol  = Canvas::rgb(t0.primary);
        uint16_t bgCol  = sel ? Canvas::rgbScaled(t0.primary, 42) : Canvas::rgbScaled(t0.primary, 14);
        uint16_t brdCol = sel ? swCol : Canvas::rgbScaled(t0.primary, 90);

        c.fillChamferRect(24, 96, 362, 74, 14, bgCol);
        c.drawChamferRect(24, 96, 362, 74, 14, sel ? 3 : 2, brdCol);
        c.fillChamferRect(40, 114, 44, 38, 8, swCol);
        c.drawText(98, 114, "MONOCHROME B&W", 3, swCol, 1);
        c.drawText(98, 144, sel ? "ACTIVE // DEFAULT" : "PURE OLED WHITE", 2,
                   Canvas::rgbScaled(t0.primary, 165), 1);
    }

    const int colW   = 174;
    const int rowH   = 88;
    const int gapX   = 14;
    const int gapY   = 14;
    const int startX = 24;
    const int startY = 186;

    for (uint8_t idx = 1; idx < ThemeManager::THEME_COUNT; ++idx) {
        const ColorTheme &th = _themes.themeAt(idx);
        bool sel = (curIdx == idx);
        int cell = idx - 1;
        int col  = cell % 2;
        int row  = cell / 2;
        int tx   = startX + col * (colW + gapX);
        int ty   = startY + row * (rowH + gapY);

        uint16_t swCol  = Canvas::rgb(th.primary);
        uint16_t bgCol  = sel ? Canvas::rgbScaled(th.primary, 45) : Canvas::rgbScaled(th.primary, 16);
        uint16_t brdCol = sel ? swCol : Canvas::rgbScaled(th.primary, 95);

        c.fillChamferRect(tx, ty, colW, rowH, 12, bgCol);
        c.drawChamferRect(tx, ty, colW, rowH, 12, sel ? 3 : 2, brdCol);

        c.fillRect(tx + 18, ty + 14, colW - 36, 10, swCol);
        c.drawTextCentered(tx + colW / 2, ty + 38, th.shortName, 2, swCol, 1);
        c.drawTextCentered(tx + colW / 2, ty + 64, sel ? "[ ACTIVE ]" : "SELECT", 1,
                           Canvas::rgbScaled(th.primary, sel ? 240 : 140), 2);
    }
}

void WatchUI::renderDisplayPwr(Canvas &c) {
    const ColorTheme &theme = _themes.current();
    drawHeader(c, "DISPLAY");

    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 110);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);
    const uint16_t cFaint   = Canvas::rgbScaled(theme.primary, 42);

    int brightPct = ((static_cast<int>(_themes.brightness()) - 30) * 100) / (255 - 30);
    if (brightPct < 5) brightPct = 5;
    char bHdr[24];
    snprintf(bHdr, sizeof(bHdr), "BRIGHTNESS: %d%%", brightPct);
    c.drawText(26, 104, bHdr, 2, cPrimary, 1);

    c.fillChamferRect(24, 138, 52, 48, 10, cSurface);
    c.drawChamferRect(24, 138, 52, 48, 10, 2, cBorder);
    c.drawTextCentered(50, 152, "-", 3, cPrimary, 1);

    c.fillChamferRect(334, 138, 52, 48, 10, cSurface);
    c.drawChamferRect(334, 138, 52, 48, 10, 2, cBorder);
    c.drawTextCentered(360, 152, "+", 3, cPrimary, 1);

    const int trackX = 86;
    const int trackY = 148;
    const int trackW = 238;
    const int trackH = 28;
    c.fillChamferRect(trackX, trackY, trackW, trackH, 7, cFaint);
    c.drawChamferRect(trackX, trackY, trackW, trackH, 7, 2, cBorder);

    int fillW = ((static_cast<int>(_themes.brightness()) - 30) * (trackW - 8)) / (255 - 30);
    if (fillW < 8) fillW = 8;
    c.fillChamferRect(trackX + 4, trackY + 4, fillW, trackH - 8, 5, cPrimary);

    c.drawText(26, 232, "AUTO-SLEEP TIMEOUT", 2, cPrimary, 1);
    const int pillW      = 66;
    const int pillGap    = 8;
    const int pillStartX = 24;
    for (int i = 0; i < 5; ++i) {
        bool sel = (_themes.sleepTimeoutSec() == kSleepOptions[i]);
        int px = pillStartX + i * (pillW + pillGap);
        c.fillChamferRect(px, 266, pillW, 54, 10, sel ? cPrimary : cSurface);
        c.drawChamferRect(px, 266, pillW, 54, 10, 2, sel ? cPrimary : cBorder);
        c.drawTextCentered(px + pillW / 2, 286, kSleepLabels[i], 2, sel ? 0x0000 : cPrimary, 1);
    }

    bool hapOn = _themes.hapticsEnabled();
    c.fillChamferRect(24, 362, 362, 70, 14, cSurface);
    c.drawChamferRect(24, 362, 362, 70, 14, 2, cBorder);
    c.drawText(42, 388, "TAP HAPTICS", 2, cPrimary, 1);

    c.fillChamferRect(284, 376, 86, 42, 9, hapOn ? cPrimary : cFaint);
    c.drawChamferRect(284, 376, 86, 42, 9, 2, cPrimary);
    c.drawTextCentered(327, 390, hapOn ? "ON" : "OFF", 2, hapOn ? 0x0000 : cMid, 1);
}

void WatchUI::renderDateTime(Canvas &c) {
    const ColorTheme &theme = _themes.current();
    drawHeader(c, "TIME & DATE");

    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 110);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    const char *labels[5] = {"HOUR", "MINUTE", "DAY", "MONTH", "YEAR"};
    char vals[5][10];
    snprintf(vals[0], sizeof(vals[0]), "%02u", _editTime.hour);
    snprintf(vals[1], sizeof(vals[1]), "%02u", _editTime.minute);
    snprintf(vals[2], sizeof(vals[2]), "%02u", _editTime.day);
    snprintf(vals[3], sizeof(vals[3]), "%02u", _editTime.month);
    snprintf(vals[4], sizeof(vals[4]), "%04u", _editTime.year);

    const int startY = 94;
    const int rowH   = 56;
    const int gapY   = 8;

    for (int i = 0; i < 5; ++i) {
        int ry = startY + i * (rowH + gapY);
        c.fillChamferRect(24, ry, 152, rowH, 10, cSurface);
        c.drawChamferRect(24, ry, 152, rowH, 10, 1, cBorder);
        c.drawText(40, ry + 20, labels[i], 2, cMid, 1);

        c.fillChamferRect(184, ry, 58, rowH, 10, cSurface);
        c.drawChamferRect(184, ry, 58, rowH, 10, 2, cBorder);
        c.drawTextCentered(213, ry + 18, "-", 3, cPrimary, 1);

        c.drawTextCentered(285, ry + 18, vals[i], 3, cPrimary, 1);

        c.fillChamferRect(328, ry, 58, rowH, 10, cSurface);
        c.drawChamferRect(328, ry, 58, rowH, 10, 2, cBorder);
        c.drawTextCentered(357, ry + 18, "+", 3, cPrimary, 1);
    }

    c.fillChamferRect(24, 424, 362, 58, 12, cPrimary);
    c.drawTextCentered(205, 444, "SAVE TO RTC", 3, 0x0000, 1);
}

void WatchUI::renderSystem(Canvas &c) {
    const ColorTheme &theme = _themes.current();
    const BatteryInfo batt  = _hw.getBatteryInfo();
    drawHeader(c, "SYSTEM INFO");

    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 175);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 110);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    c.fillChamferRect(24, 96, 362, 208, 14, cSurface);
    c.drawChamferRect(24, 96, 362, 208, 14, 2, cBorder);

    char line1[40], line2[40], line3[40], line4[40], line5[40];
    snprintf(line1, sizeof(line1), "HW: LILYGO T-WATCH ULTRA");
    if (batt.percent >= 0) {
        snprintf(line2, sizeof(line2), "BATT: %d%%  %u MV", batt.percent, batt.mv);
    } else {
        snprintf(line2, sizeof(line2), "BATT: %u MV", batt.mv);
    }
    const char *pwrState = batt.charging ? "CHARGING" : (batt.vbusPresent ? "USB POWER" : "ON BATTERY");
    snprintf(line3, sizeof(line3), "PWR:  %s  %.0fC", pwrState, batt.dieTempC);
    snprintf(line4, sizeof(line4), "PMU:  %s  RTC: %s", _hw.hasPmu() ? "OK" : "ERR", _hw.hasRtc() ? "OK" : "ERR");
    snprintf(line5, sizeof(line5), "TP:   %s  PSRAM: %uKB",
             _hw.hasTouch() ? _hw.touchModel() : "ERR",
             static_cast<unsigned>(ESP.getPsramSize() / 1024));

    c.drawText(42, 118, line1, 2, cPrimary, 1);
    c.drawHLine(42, 144, 326, Canvas::rgbScaled(theme.primary, 50));
    c.drawText(42, 160, line2, 2, cPrimary, 1);
    c.drawText(42, 194, line3, 2, cMid,     1);
    c.drawText(42, 228, line4, 2, cMid,     1);
    c.drawText(42, 262, line5, 2, cMid,     1);

    SdManager &sd = SdManager::instance();
    char sdLine[40];
    if (sd.cardPresent(_hw)) {
        snprintf(sdLine, sizeof(sdLine), "SD: IN  %s", sd.statusLabel());
    } else {
        snprintf(sdLine, sizeof(sdLine), "SD: OUT  %s", sd.backendBadge());
    }
    c.fillChamferRect(24, 318, 362, 52, 10, cSurface);
    c.drawChamferRect(24, 318, 362, 52, 10, 2, cBorder);
    c.drawText(42, 336, sdLine, 2, cPrimary, 1);
    c.drawChevron(368, 344, 8, 6, 2, 2, cPrimary);

    c.fillChamferRect(24, 384, 174, 86, 12, cSurface);
    c.drawChamferRect(24, 384, 174, 86, 12, 2, cPrimary);
    c.drawTextCentered(111, 410, "REPLAY", 2, cPrimary, 1);
    c.drawTextCentered(111, 436, "CGB INTRO", 2, cMid, 1);

    c.fillChamferRect(212, 384, 174, 86, 12, cPrimary);
    c.drawTextCentered(299, 410, "REBOOT", 2, 0x0000, 1);
    c.drawTextCentered(299, 436, "WATCH", 2, 0x0000, 1);
}

void WatchUI::renderSdMemory(Canvas &c) {
    const ColorTheme &theme = _themes.current();
    SdManager &sd = SdManager::instance();
    drawHeader(c, "SD MEMORY", sd.backendBadge());

    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 22);
    const uint16_t brd  = Canvas::rgbScaled(theme.primary, 110);

    const bool present = sd.cardPresent(_hw);
    const bool mounted = sd.isMounted();

    // Widget 1 — card presence / mount
    c.fillChamferRect(24, 92, 362, 72, 12, dark);
    c.drawChamferRect(24, 92, 362, 72, 12, 2, brd);
    c.drawText(40, 108, "CARD", 2, dim, 1);
    c.drawTextRight(370, 108, present ? "INSERTED" : "EMPTY", 2, pri, 1);
    c.drawText(40, 136, "MOUNT", 2, dim, 1);
    char mountBuf[24];
    snprintf(mountBuf, sizeof(mountBuf), "%s  %s",
             mounted ? sd.backendBadge() : "—",
             sd.statusLabel());
    c.drawTextRight(370, 136, mountBuf, 2, mid, 1);

    // Widget 2 — capacity bar (free / used / total)
    c.fillChamferRect(24, 176, 362, 100, 12, dark);
    c.drawChamferRect(24, 176, 362, 100, 12, 2, brd);
    c.drawText(40, 192, "CAPACITY", 2, dim, 1);
    char capBuf[36];
    if (mounted && sd.totalMB() > 0.05f) {
        snprintf(capBuf, sizeof(capBuf), "%.0f / %.0f MB", sd.freeMB(), sd.totalMB());
    } else {
        snprintf(capBuf, sizeof(capBuf), present ? "MOUNTING…" : "NO VOLUME");
    }
    c.drawTextRight(370, 192, capBuf, 2, pri, 1);

    const int trackX = 40;
    const int trackY = 228;
    const int trackW = 330;
    const int trackH = 22;
    c.fillChamferRect(trackX, trackY, trackW, trackH, 6, Canvas::rgbScaled(theme.primary, 36));
    c.drawChamferRect(trackX, trackY, trackW, trackH, 6, 1, brd);
    if (mounted && sd.totalMB() > 0.05f) {
        float usedRatio = sd.usedMB() / sd.totalMB();
        if (usedRatio < 0.0f) usedRatio = 0.0f;
        if (usedRatio > 1.0f) usedRatio = 1.0f;
        int fillW = static_cast<int>(usedRatio * (trackW - 6));
        if (fillW < 4 && usedRatio > 0.0f) fillW = 4;
        if (fillW > 0) {
            c.fillChamferRect(trackX + 3, trackY + 3, fillW, trackH - 6, 4, pri);
        }
        char usedBuf[36];
        snprintf(usedBuf, sizeof(usedBuf), "USED %.0f MB", sd.usedMB());
        c.drawText(40, 256, usedBuf, 1, mid, 1);
    }

    // Widget 3 — note / file counts
    c.fillChamferRect(24, 290, 174, 110, 12, dark);
    c.drawChamferRect(24, 290, 174, 110, 12, 2, brd);
    c.drawText(40, 308, "NOTES", 2, dim, 1);
    char notesBuf[16];
    snprintf(notesBuf, sizeof(notesBuf), "%d",
             mounted ? sd.noteFileCount() : _notesApp.noteCount());
    c.drawText(40, 348, notesBuf, 4, pri, 1);

    c.fillChamferRect(212, 290, 174, 110, 12, dark);
    c.drawChamferRect(212, 290, 174, 110, 12, 2, brd);
    c.drawText(228, 308, "OTHER", 2, dim, 1);
    char otherBuf[16];
    snprintf(otherBuf, sizeof(otherBuf), "%d", mounted ? sd.otherFileCount() : 0);
    c.drawText(228, 348, otherBuf, 4, pri, 1);

    // Actions
    c.fillChamferRect(24, 424, 174, 58, 10, dark);
    c.drawChamferRect(24, 424, 174, 58, 10, 2, pri);
    c.drawTextCentered(111, 444, "REFRESH", 2, pri, 1);

    c.fillChamferRect(212, 424, 174, 58, 10, pri);
    c.drawTextCentered(299, 444, "NOTES", 2, 0x0000, 1);
}

void WatchUI::renderProcesses(Canvas &c) {
    const ColorTheme &theme = _themes.current();
    const WatchTime wt = _hw.getTime();
    char timeHdr[8];
    snprintf(timeHdr, sizeof(timeHdr), "%02u:%02u", wt.hour, wt.minute);
    drawHeader(c, "PROCESSES", timeHdr);

    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 110);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 90);

    const int rowX = 24;
    const int rowW = 362;
    const int rowH = 46;
    const int gapY = 4;
    const int startY = 84;

    for (int i = 0; i < RP_COUNT; ++i) {
        int y = startY + i * (rowH + gapY);
        bool on = _themes.processEnabled(static_cast<uint8_t>(i));
        bool live = radioLive(static_cast<uint8_t>(i));
        c.fillChamferRect(rowX, y, rowW, rowH, 10, cSurface);
        c.drawChamferRect(rowX, y, rowW, rowH, 10, live ? 3 : 2, on ? cBorder : cDim);
        c.drawText(rowX + 16, y + 14, kRadioProcNames[i], 2, on ? cPrimary : cDim, 1);
        c.drawText(rowX + 148, y + 14, live ? "LIVE" : "IDLE", 2, live ? cPrimary : cMid, 1);

        const int tx = rowX + rowW - 86;
        const int ty = y + 8;
        c.fillChamferRect(tx, ty, 70, 30, 8, on ? cPrimary : cSurface);
        c.drawChamferRect(tx, ty, 70, 30, 8, 2, on ? cPrimary : cDim);
        c.drawTextCentered(tx + 35, ty + 8, on ? "ON" : "OFF", 2, on ? 0x0000 : cDim, 1);
    }
}
