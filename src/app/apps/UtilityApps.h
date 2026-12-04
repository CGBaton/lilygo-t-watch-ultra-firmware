#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"

// ============================================================================
// 1. Real Onboard Sensors Monitor (AXP2101 PMU + On-Demand BHI260AP IMU + I2C Probe)
// ============================================================================
class SensorsApp {
public:
    SensorsApp();

    void onEnter(HardwareManager &hw);
    void onExit(HardwareManager &hw);
    bool update(HardwareManager &hw);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw);
    void render(Canvas &c, const ColorTheme &theme, const HardwareManager &hw);

private:
    bool enableImu(HardwareManager &hw);
    void disableImu(HardwareManager &hw);
    void refreshI2cProbe(HardwareManager &hw);

    bool _imuProbed   = false;
    bool _imuReady    = false;
    bool _imuActive   = false;
    char _imuStatus[36] = "IMU OFF (TAP PWR)";

    float _ax = 0.0f, _ay = 0.0f, _az = 0.0f;
    float _gx = 0.0f, _gy = 0.0f, _gz = 0.0f;
    float _pitchDeg = 0.0f, _rollDeg = 0.0f;
    bool _hasImuData = false;

    uint8_t _i2cAddrs[16];
    int _i2cCount = 0;

    uint32_t _lastPollMs = 0;
};

// ============================================================================
// 2. Stopwatch & Countdown Timer (with DRV2605 Haptic Alert)
// ============================================================================
class TimerApp {
public:
    TimerApp();

    bool update(HardwareManager &hw);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw);
    void render(Canvas &c, const ColorTheme &theme);

    bool isRunning() const { return _swRunning || _cdRunning || _cdAlertActive; }

private:
    uint8_t _tab = 0; // 0=STOPWATCH, 1=COUNTDOWN

    // Stopwatch
    bool _swRunning = false;
    uint32_t _swStartMs = 0;
    uint32_t _swAccumMs = 0;
    static constexpr int MAX_LAPS = 4;
    uint32_t _laps[MAX_LAPS] = {0};
    int _lapCount = 0;

    // Countdown
    bool _cdRunning = false;
    bool _cdAlertActive = false;
    uint32_t _cdSetSec = 180; // Default 3:00
    uint32_t _cdRemainMs = 180000;
    uint32_t _cdLastTickMs = 0;
    uint32_t _cdAlertLastMs = 0;
    int _cdAlertPulses = 0;

    uint32_t _lastRenderMs = 0;
};

// ============================================================================
// 3. Pure AMOLED Flashlight (Torch)
// ============================================================================
class TorchApp {
public:
    TorchApp();

    void onEnter(HardwareManager &hw, const ThemeManager &themes);
    void onExit(HardwareManager &hw, const ThemeManager &themes);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw, const ThemeManager &themes);
    void render(Canvas &c);

private:
    void applyLevel(HardwareManager &hw);

    uint8_t _levelIdx = 2; // 0=25%, 1=50%, 2=75%, 3=100%
};
