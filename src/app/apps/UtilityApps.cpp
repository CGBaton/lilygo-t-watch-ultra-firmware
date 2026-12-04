#include "UtilityApps.h"
#include "../../hw/BoardConfig.h"

#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <SensorBHI260AP.hpp>
#include <bosch/BoschSensorDataHelper.hpp>
#define BOSCH_BHI260_KLIO
#include <BoschFirmware.h>

namespace {

static bool rectHit(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static SensorBHI260AP s_bhy;
static SensorXYZ s_accel(SensorBHI260AP::ACCEL_PASSTHROUGH, s_bhy);
static SensorXYZ s_gyro(SensorBHI260AP::GYRO_PASSTHROUGH, s_bhy);

static const char *i2cChipTag(uint8_t addr) {
    switch (addr) {
        case 0x1A: return "TP";
        case 0x20: return "EXP";
        case 0x28: return "BHI";
        case 0x29: return "BHI";
        case 0x34: return "PMU";
        case 0x51: return "RTC";
        case 0x5A: return "DRV";
        default:   return "DEV";
    }
}

} // namespace

// ============================================================================
// 1. SensorsApp
// ============================================================================
SensorsApp::SensorsApp() {}

void SensorsApp::refreshI2cProbe(HardwareManager &hw) {
    _i2cCount = hw.scanI2cDevices(_i2cAddrs, 16);
}

void SensorsApp::onEnter(HardwareManager &hw) {
    refreshI2cProbe(hw);
}

void SensorsApp::onExit(HardwareManager &hw) {
    // Keep IMU rail OFF when leaving if user didn't leave it explicitly active,
    // or power down to preserve watch battery cleanly.
    if (_imuActive) {
        disableImu(hw);
    }
}

bool SensorsApp::enableImu(HardwareManager &hw) {
    if (!hw.setSensorPower(true)) {
        snprintf(_imuStatus, sizeof(_imuStatus), "ALDO4 RAIL FAIL");
        return false;
    }

    // Quick I2C ACK check for BHI260AP @ 0x28
    Wire.beginTransmission(BoardConfig::I2C_ADDR_BHI260);
    bool present = (Wire.endTransmission() == 0);
    refreshI2cProbe(hw);

    if (!present) {
        _imuProbed = true;
        _imuReady  = false;
        _imuActive = false;
        hw.setSensorPower(false);
        snprintf(_imuStatus, sizeof(_imuStatus), "BHI260AP NOT FOUND");
        Serial.println("[SENS] BHI260AP @ 0x28: NOT FOUND");
        return false;
    }

    Serial.println("[SENS] Loading BHI260AP firmware (KLIO)...");
    s_bhy.setPins(-1);
    s_bhy.setFirmware(bosch_firmware_image, bosch_firmware_size, bosch_firmware_type, false);
    s_bhy.setBootFromFlash(false);

    if (!s_bhy.begin(Wire, BoardConfig::I2C_ADDR_BHI260, BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL)) {
        _imuProbed = true;
        _imuReady  = false;
        _imuActive = false;
        hw.setSensorPower(false);
        snprintf(_imuStatus, sizeof(_imuStatus), "BHI260 ERR %d", s_bhy.getError());
        Serial.printf("[SENS] BHI260AP begin failed: %d\n", s_bhy.getError());
        return false;
    }

    s_bhy.setRemapAxes(SensorBHI260AP::TOP_LAYER_BOTTOM_RIGHT_CORNER);
    s_accel.enable(50.0f, 0);
    s_gyro.enable(50.0f, 0);

    _imuProbed  = true;
    _imuReady   = true;
    _imuActive  = true;
    _hasImuData = false;
    snprintf(_imuStatus, sizeof(_imuStatus), "BHI260AP OK (50HZ)");
    Serial.println("[SENS] BHI260AP OK (Accel + Gyro @ 50Hz)");
    return true;
}

void SensorsApp::disableImu(HardwareManager &hw) {
    if (_imuReady) {
        s_accel.disable();
        s_gyro.disable();
    }
    _imuReady   = false;
    _imuActive  = false;
    _hasImuData = false;
    hw.setSensorPower(false);
    refreshI2cProbe(hw);
    snprintf(_imuStatus, sizeof(_imuStatus), "IMU OFF (TAP PWR)");
}

bool SensorsApp::update(HardwareManager &hw) {
    (void)hw;
    const uint32_t now = millis();
    if (_imuActive && _imuReady) {
        if (now - _lastPollMs >= 60) {
            _lastPollMs = now;
            s_bhy.update();
            if (s_accel.hasUpdated()) {
                _ax = s_accel.getX();
                _ay = s_accel.getY();
                _az = s_accel.getZ();
                _pitchDeg = atan2f(-_ax, sqrtf(_ay * _ay + _az * _az)) * 57.2958f;
                _rollDeg  = atan2f(_ay, _az) * 57.2958f;
                _hasImuData = true;
            }
            if (s_gyro.hasUpdated()) {
                _gx = s_gyro.getX();
                _gy = s_gyro.getY();
                _gz = s_gyro.getZ();
                _hasImuData = true;
            }
            return true;
        }
    } else if (now - _lastPollMs >= 1000) {
        _lastPollMs = now;
        return true;
    }
    return false;
}

bool SensorsApp::handleTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        return true;
    }
    if (ev.type != GestureType::TAP) return false;
    const int x = ev.x, y = ev.y;

    // Header ESC
    if (rectHit(x, y, 12, 16, 100, 56)) {
        return true;
    }

    // IMU PWR toggle button (x=24, y=90, w=206, h=46)
    if (rectHit(x, y, 24, 90, 206, 46)) {
        if (_imuActive) {
            disableImu(hw);
        } else {
            enableImu(hw);
        }
        return false;
    }

    // I2C RESCAN button (x=242, y=90, w=144, h=46)
    if (rectHit(x, y, 242, 90, 144, 46)) {
        refreshI2cProbe(hw);
        return false;
    }
    return false;
}

void SensorsApp::render(Canvas &c, const ColorTheme &theme, const HardwareManager &hw) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    // Controls row: IMU PWR | I2C PROBE
    c.fillChamferRect(24, 90, 206, 46, 9, _imuActive ? cPrimary : cSurface);
    c.drawChamferRect(24, 90, 206, 46, 9, 2, cPrimary);
    c.drawTextCentered(127, 106, _imuActive ? "IMU BHI: ON" : "IMU BHI: OFF", 2, _imuActive ? 0x0000 : cPrimary, 1);

    c.fillChamferRect(242, 90, 144, 46, 9, cSurface);
    c.drawChamferRect(242, 90, 144, 46, 9, 2, cBorder);
    c.drawTextCentered(314, 106, "I2C SCAN", 2, cPrimary, 1);

    // Card 1: AXP2101 Power & Thermal Telemetry (always physically present)
    BatteryInfo batt = const_cast<HardwareManager &>(hw).getBatteryInfo();
    c.fillChamferRect(24, 148, 362, 102, 12, cSurface);
    c.drawChamferRect(24, 148, 362, 102, 12, 2, cBorder);
    c.drawText(38, 158, "AXP2101 PMU [OK]", 2, cPrimary, 1);
    c.drawHLine(38, 180, 334, Canvas::rgbScaled(theme.primary, 50));

    char b1[44], b2[44];
    snprintf(b1, sizeof(b1), "BAT: %d%% (%uMV)  SYS: %uMV",
             batt.percent >= 0 ? batt.percent : 0, batt.mv, batt.sysMv);
    snprintf(b2, sizeof(b2), "VBUS: %uMV   DIE: %.1fC", batt.vbusMv, batt.dieTempC);
    c.drawText(38, 192, b1, 2, cMid, 1);
    c.drawText(38, 220, b2, 2, cMid, 1);

    // Card 2: BHI260AP 6-Axis IMU (only shows live data when probed OK & ON)
    c.fillChamferRect(24, 260, 362, 134, 12, cSurface);
    c.drawChamferRect(24, 260, 362, 134, 12, 2, _imuActive ? cPrimary : cBorder);
    c.drawText(38, 270, _imuStatus, 2, _imuActive ? cPrimary : cMid, 1);
    c.drawHLine(38, 292, 334, Canvas::rgbScaled(theme.primary, 50));

    if (_imuActive && _imuReady) {
        char accLine[44], gyrLine[44], tiltLine[44];
        if (_hasImuData) {
            snprintf(accLine, sizeof(accLine), "ACC: %+.2f %+.2f %+.2f G", _ax, _ay, _az);
            snprintf(gyrLine, sizeof(gyrLine), "GYR: %+.0f %+.0f %+.0f D/S", _gx, _gy, _gz);
            snprintf(tiltLine, sizeof(tiltLine), "PITCH: %+.1f   ROLL: %+.1f", _pitchDeg, _rollDeg);
        } else {
            snprintf(accLine, sizeof(accLine), "ACC: WAITING SAMPLES...");
            snprintf(gyrLine, sizeof(gyrLine), "GYR: WAITING SAMPLES...");
            snprintf(tiltLine, sizeof(tiltLine), "PITCH: --.-   ROLL: --.-");
        }
        c.drawText(38, 304, accLine, 2, cPrimary, 1);
        c.drawText(38, 332, gyrLine, 2, cMid, 1);
        c.drawText(38, 362, tiltLine, 2, cMid, 1);
    } else {
        c.drawTextCentered(205, 322, "ALDO4 1.8V POWERED DOWN", 2, cDim, 1);
        c.drawTextCentered(205, 350, "TAP [IMU BHI: OFF] TO START", 1, cDim, 1);
    }

    // Card 3: Verified Physical I2C Bus Devices (zero fake entries)
    c.fillChamferRect(24, 404, 362, 80, 12, cSurface);
    c.drawChamferRect(24, 404, 362, 80, 12, 1, cBorder);
    char hdr[36];
    snprintf(hdr, sizeof(hdr), "I2C BUS PROBE (%d OK):", _i2cCount);
    c.drawText(38, 414, hdr, 1, cDim, 1);

    char line1[46] = {0};
    char line2[46] = {0};
    for (int i = 0; i < _i2cCount; ++i) {
        char tok[14];
        snprintf(tok, sizeof(tok), "0X%02X(%s) ", _i2cAddrs[i], i2cChipTag(_i2cAddrs[i]));
        if (strlen(line1) + strlen(tok) < 38) strcat(line1, tok);
        else if (strlen(line2) + strlen(tok) < 38) strcat(line2, tok);
    }
    c.drawText(38, 434, line1, 1, cPrimary, 1);
    if (line2[0]) {
        c.drawText(38, 456, line2, 1, cMid, 1);
    }
}

// ============================================================================
// 2. TimerApp (Stopwatch + Countdown Timer with DRV2605 Haptic Alert)
// ============================================================================
TimerApp::TimerApp() {}

bool TimerApp::update(HardwareManager &hw) {
    const uint32_t now = millis();
    bool dirty = false;

    // Update countdown clock
    if (_cdRunning) {
        uint32_t dt = now - _cdLastTickMs;
        _cdLastTickMs = now;
        if (dt >= _cdRemainMs) {
            _cdRemainMs = 0;
            _cdRunning = false;
            _cdAlertActive = true;
            _cdAlertPulses = 0;
            _cdAlertLastMs = 0;
            dirty = true;
        } else {
            _cdRemainMs -= dt;
        }
    }

    // DRV2605 haptic alert pulse pattern when countdown finishes (4 strong pulses)
    if (_cdAlertActive) {
        if (now - _cdAlertLastMs >= 450) {
            _cdAlertLastMs = now;
            if (_cdAlertPulses < 4) {
                hw.hapticAlert(47); // Strong buzz/click in DRV2605 library 1 (auto-returns to standby)
                _cdAlertPulses++;
                dirty = true;
            }
        }
    }

    if ((_swRunning || _cdRunning) && (now - _lastRenderMs >= 65)) {
        _lastRenderMs = now;
        dirty = true;
    }

    return dirty;
}

bool TimerApp::handleTouch(const TouchEvent &ev, HardwareManager &hw) {
    (void)hw;
    if (ev.type == GestureType::SWIPE_RIGHT) {
        return true;
    }
    if (ev.type != GestureType::TAP) return false;
    const int x = ev.x, y = ev.y;

    // Header ESC
    if (rectHit(x, y, 12, 16, 100, 56)) {
        return true;
    }

    // Mode tabs (y=88..134): STOPWATCH | COUNTDOWN
    if (rectHit(x, y, 24, 88, 174, 44)) {
        _tab = 0;
        return false;
    }
    if (rectHit(x, y, 212, 88, 174, 44)) {
        _tab = 1;
        return false;
    }

    if (_tab == 0) {
        // Stopwatch controls (y=260..324): START/STOP | LAP | RESET
        if (rectHit(x, y, 24, 260, 146, 58)) {
            if (_swRunning) {
                _swAccumMs += millis() - _swStartMs;
                _swRunning = false;
            } else {
                _swStartMs = millis();
                _swRunning = true;
            }
            return false;
        }
        if (rectHit(x, y, 180, 260, 98, 58)) {
            uint32_t cur = _swAccumMs + (_swRunning ? (millis() - _swStartMs) : 0);
            if (cur > 0) {
                for (int i = MAX_LAPS - 1; i > 0; --i) _laps[i] = _laps[i - 1];
                _laps[0] = cur;
                if (_lapCount < MAX_LAPS) _lapCount++;
            }
            return false;
        }
        if (rectHit(x, y, 288, 260, 98, 58)) {
            _swRunning = false;
            _swAccumMs = 0;
            _lapCount = 0;
            return false;
        }
    } else {
        // Countdown controls
        // Quick adjust row (y=264..320): -1M | +1M | +5M | RST
        auto adjustSec = [&](int32_t deltaSec) {
            if (_cdRunning) return;
            _cdAlertActive = false;
            int32_t ns = static_cast<int32_t>(_cdSetSec) + deltaSec;
            if (ns < 60) ns = 60;
            if (ns > 5940) ns = 5940; // 99 min max
            _cdSetSec = static_cast<uint32_t>(ns);
            _cdRemainMs = _cdSetSec * 1000UL;
        };

        if (rectHit(x, y, 24, 264, 84, 54)) { adjustSec(-60); return false; }
        if (rectHit(x, y, 116, 264, 84, 54)) { adjustSec(+60); return false; }
        if (rectHit(x, y, 208, 264, 84, 54)) { adjustSec(+300); return false; }
        if (rectHit(x, y, 300, 264, 86, 54)) {
            _cdRunning = false;
            _cdAlertActive = false;
            _cdRemainMs = _cdSetSec * 1000UL;
            return false;
        }

        // Big START / PAUSE / DISMISS button (y=342..410)
        if (rectHit(x, y, 24, 342, 362, 66)) {
            if (_cdAlertActive) {
                _cdAlertActive = false;
                _cdRemainMs = _cdSetSec * 1000UL;
            } else if (_cdRunning) {
                _cdRunning = false;
            } else {
                if (_cdRemainMs == 0) _cdRemainMs = _cdSetSec * 1000UL;
                _cdLastTickMs = millis();
                _cdRunning = true;
            }
            return false;
        }
    }
    return false;
}

void TimerApp::render(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    // Top mode tabs
    c.fillChamferRect(24, 88, 174, 44, 9, _tab == 0 ? cPrimary : cSurface);
    c.drawChamferRect(24, 88, 174, 44, 9, 2, _tab == 0 ? cPrimary : cBorder);
    c.drawTextCentered(111, 103, "STOPWATCH", 2, _tab == 0 ? 0x0000 : cPrimary, 1);

    c.fillChamferRect(212, 88, 174, 44, 9, _tab == 1 ? cPrimary : cSurface);
    c.drawChamferRect(212, 88, 174, 44, 9, 2, _tab == 1 ? cPrimary : cBorder);
    c.drawTextCentered(299, 103, "COUNTDOWN", 2, _tab == 1 ? 0x0000 : cPrimary, 1);

    // Big readout frame (y=146..244)
    c.fillChamferRect(24, 146, 362, 98, 14, cSurface);
    c.drawChamferRect(24, 146, 362, 98, 14, 2, _cdAlertActive ? cPrimary : cBorder);

    if (_tab == 0) {
        uint32_t ms = _swAccumMs + (_swRunning ? (millis() - _swStartMs) : 0);
        uint32_t mins = ms / 60000UL;
        uint32_t secs = (ms / 1000UL) % 60UL;
        uint32_t cs   = (ms / 10UL) % 100UL;
        char tBuf[20];
        snprintf(tBuf, sizeof(tBuf), "%02lu:%02lu.%02lu",
                 static_cast<unsigned long>(mins),
                 static_cast<unsigned long>(secs),
                 static_cast<unsigned long>(cs));
        c.drawTextCentered(205, 176, tBuf, 5, cPrimary, 1);

        // Controls: START/STOP | LAP | RESET
        c.fillChamferRect(24, 260, 146, 58, 10, _swRunning ? cSurface : cPrimary);
        c.drawChamferRect(24, 260, 146, 58, 10, 2, cPrimary);
        c.drawTextCentered(97, 281, _swRunning ? "STOP" : "START", 2, _swRunning ? cPrimary : 0x0000, 1);

        c.fillChamferRect(180, 260, 98, 58, 10, cSurface);
        c.drawChamferRect(180, 260, 98, 58, 10, 2, cBorder);
        c.drawTextCentered(229, 281, "LAP", 2, cPrimary, 1);

        c.fillChamferRect(288, 260, 98, 58, 10, cSurface);
        c.drawChamferRect(288, 260, 98, 58, 10, 2, cBorder);
        c.drawTextCentered(337, 281, "RESET", 2, cPrimary, 1);

        // Laps card (y=332..482)
        c.fillChamferRect(24, 332, 362, 150, 12, cSurface);
        c.drawChamferRect(24, 332, 362, 150, 12, 1, cBorder);
        c.drawText(38, 342, "LAP LOG", 1, cDim, 1);
        c.drawHLine(38, 356, 334, Canvas::rgbScaled(theme.primary, 45));
        if (_lapCount == 0) {
            c.drawTextCentered(205, 404, "NO LAPS RECORDED", 2, cDim, 1);
        } else {
            for (int i = 0; i < _lapCount; ++i) {
                uint32_t lm = _laps[i];
                char lStr[32];
                snprintf(lStr, sizeof(lStr), "LAP %d   %02lu:%02lu.%02lu",
                         _lapCount - i,
                         static_cast<unsigned long>(lm / 60000UL),
                         static_cast<unsigned long>((lm / 1000UL) % 60UL),
                         static_cast<unsigned long>((lm / 10UL) % 100UL));
                c.drawText(38, 366 + i * 28, lStr, 2, i == 0 ? cPrimary : cMid, 1);
            }
        }
    } else {
        uint32_t remSec = (_cdRemainMs + 999UL) / 1000UL;
        if (_cdRemainMs == 0) remSec = 0;
        char tBuf[20];
        if (_cdAlertActive) {
            snprintf(tBuf, sizeof(tBuf), "TIME UP!");
            c.drawTextCentered(205, 178, tBuf, 4, cPrimary, 2);
        } else {
            snprintf(tBuf, sizeof(tBuf), "%02lu:%02lu",
                     static_cast<unsigned long>(remSec / 60UL),
                     static_cast<unsigned long>(remSec % 60UL));
            c.drawTextCentered(205, 174, tBuf, 6, cPrimary, 2);
        }

        // Quick adjust buttons: -1M | +1M | +5M | RST
        static const char *kAdj[4] = {"-1M", "+1M", "+5M", "RST"};
        for (int i = 0; i < 4; ++i) {
            int bx = 24 + i * 92;
            int bw = (i == 3) ? 86 : 84;
            c.fillChamferRect(bx, 264, bw, 54, 9, cSurface);
            c.drawChamferRect(bx, 264, bw, 54, 9, 2, _cdRunning ? cDim : cBorder);
            c.drawTextCentered(bx + bw / 2, 284, kAdj[i], 2, _cdRunning ? cDim : cPrimary, 1);
        }

        // Big START / PAUSE / DISMISS button
        const char *btnLbl = _cdAlertActive ? "DISMISS ALERT" : (_cdRunning ? "PAUSE" : "START TIMER");
        c.fillChamferRect(24, 342, 362, 66, 12, _cdRunning ? cSurface : cPrimary);
        c.drawChamferRect(24, 342, 362, 66, 12, 2, cPrimary);
        c.drawTextCentered(205, 365, btnLbl, 3, _cdRunning ? cPrimary : 0x0000, 1);

        c.drawTextCentered(205, 434, "DRV2605 HAPTIC ALERT ON FINISH", 1, cDim, 1);
    }
}

// ============================================================================
// 3. TorchApp (Clean Pure-White AMOLED Flashlight)
// ============================================================================
namespace {
static const uint8_t kTorchLevels[4] = {75, 135, 195, 255};
static const char *kTorchLabels[4]   = {"25%", "50%", "75%", "100%"};
} // namespace

TorchApp::TorchApp() {}

void TorchApp::applyLevel(HardwareManager &hw) {
    hw.display().setBrightness(kTorchLevels[_levelIdx]);
}

void TorchApp::onEnter(HardwareManager &hw, const ThemeManager &themes) {
    (void)themes;
    _levelIdx = 2; // Start at clean 75%
    applyLevel(hw);
}

void TorchApp::onExit(HardwareManager &hw, const ThemeManager &themes) {
    hw.display().setBrightness(themes.brightness());
}

bool TorchApp::handleTouch(const TouchEvent &ev, HardwareManager &hw, const ThemeManager &themes) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        onExit(hw, themes);
        return true;
    }
    if (ev.type != GestureType::TAP) return false;

    // Bottom EXIT pill (x=135, y=428, w=140, h=52)
    if (rectHit(ev.x, ev.y, 135, 428, 140, 52)) {
        onExit(hw, themes);
        return true;
    }

    // Tap anywhere else cycles brightness 25% -> 50% -> 75% -> 100%
    _levelIdx = (_levelIdx + 1) % 4;
    applyLevel(hw);
    return false;
}

void TorchApp::render(Canvas &c) {
    c.clear(0xFFFF); // Pure bright AMOLED white

    // Minimal dark badge at bottom showing level + EXIT control
    c.fillChamferRect(135, 428, 140, 52, 12, 0x0000);
    c.drawTextCentered(205, 438, "EXIT", 2, 0xFFFF, 1);
    char lvl[16];
    snprintf(lvl, sizeof(lvl), "LVL %s", kTorchLabels[_levelIdx]);
    c.drawTextCentered(205, 460, lvl, 1, Canvas::rgb(180, 180, 180), 1);
}
