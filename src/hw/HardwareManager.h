#pragma once

#include <stdint.h>
#include "DisplayCO5300.h"

#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>
#include <ExtensionIOXL9555.hpp>
#include <SensorPCF85063.hpp>
#include <SensorDRV2605.hpp>
#include <touch/TouchDrvCST92xx.h>

enum class GestureType : uint8_t {
    NONE = 0,
    TAP,
    SWIPE_UP,
    SWIPE_DOWN,
    SWIPE_LEFT,
    SWIPE_RIGHT,
    DRAG,
    RELEASE
};

struct TouchEvent {
    GestureType type = GestureType::NONE;
    int16_t x = 0;
    int16_t y = 0;
    int16_t startX = 0;
    int16_t startY = 0;
    // Second finger (CST92xx supports 2). fingers==2 during pinch/pan-zoom.
    int16_t x2 = 0;
    int16_t y2 = 0;
    uint8_t fingers = 0;
};

struct WatchTime {
    uint16_t year   = 2026;
    uint8_t  month  = 12;
    uint8_t  day    = 3;
    uint8_t  hour   = 12;
    uint8_t  minute = 0;
    uint8_t  second = 0;
    uint8_t  weekday = 4; // 0=Sun..6=Sat
};

struct BatteryInfo {
    int percent        = -1;
    uint16_t mv        = 0;
    uint16_t vbusMv    = 0;
    uint16_t sysMv     = 0;
    bool charging      = false;
    bool vbusPresent   = false;
    bool battConnected = false;
    float dieTempC     = 0.0f;
};

class HardwareManager {
public:
    HardwareManager();

    bool begin();
    void update();

    DisplayCO5300 &display() { return _display; }

    // Touch & gesture polling
    bool pollTouch(TouchEvent &outEvent);
    bool isTouching() const { return _touchActive; }
    void consumeTouchUntilRelease(uint32_t cooldownMs = 180);
    // When true: emit DRAG/TAP/RELEASE only (no mid-gesture SWIPE). For image pan/pinch.
    void setTouchDragOnly(bool enabled) { _touchDragOnly = enabled; }
    bool touchDragOnly() const { return _touchDragOnly; }

    // Physical buttons: GPIO0 user/DOWN vs PMU PWR (kept separate)
    bool consumeDownButton();
    bool consumePwrButton();
    // Legacy combined poll — true if either outer button fired
    bool consumeWakeOrBackButton();

    // Screen sleep / wake (manages XL9555 DISP_EN + CO5300 + brightness)
    void sleepScreen();
    void wakeScreen(uint8_t targetBrightness);
    bool isScreenAsleep() const { return _screenAsleep; }

    // Hide panel only — CPU/apps/radios keep running (not full idle sleep)
    void hideScreen();
    void showScreen(uint8_t targetBrightness);
    bool isScreenHidden() const { return _screenHidden; }

    // RTC time management (PCF85063A with fallback to millis clock)
    WatchTime getTime();
    void setTime(const WatchTime &t);
    void applyUtcEpochToRtc(int64_t utcEpoch, int8_t tzOffsetHours);

    // PMU battery telemetry (AXP2101)
    BatteryInfo getBatteryInfo();

    // On-demand peripheral power rails (ALL OFF at boot to preserve battery)
    bool setGpsPower(bool on);
    bool isGpsPowered() const { return _gpsPowered; }

    bool setLoraPower(bool on);
    bool isLoraPowered() const { return _loraPowered; }

    bool setSensorPower(bool on);
    bool isSensorPowered() const { return _sensorPowered; }

    bool setSdPower(bool on);
    bool isSdPowered() const { return _sdPowered; }
    bool isSdCardInserted();

    // Shared SPI2 bus init for SX1262 LoRa & microSD
    void ensureSharedSpi();

    // Quick I2C address scanner (0x08..0x77)
    int scanI2cDevices(uint8_t *outAddrs, int maxCount);

    // One-shot boot probe of Wi-Fi, GPS UART, SX1262 LoRa, and BHI260AP IMU;
    // powers all optional radios/sensors back OFF immediately after probing.
    void probeOptionalPeripherals();

    // Haptic feedback (DRV2605, kept in low-power standby when idle)
    void setHapticsEnabled(bool enabled) { _hapticsEnabled = enabled; }
    void hapticTick(uint8_t effect = 1);
    void hapticAlert(uint8_t effect = 47);
    void setHapticStandby();

    // Hardware probe flags
    bool hasPmu() const      { return _pmuOk; }
    bool hasExpander() const { return _expOk; }
    bool hasTouch() const    { return _touchOk; }
    bool hasRtc() const      { return _rtcOk; }
    bool hasHaptic() const   { return _hapticOk; }
    const char *touchModel() const { return _touchModel; }

    static uint8_t calcWeekday(uint16_t y, uint8_t m, uint8_t d);

private:
    bool initPMU();
    bool initExpander();
    bool initTouch();
    bool initRTC();
    bool initHaptic();
    void updateBatteryCache();

    DisplayCO5300 _display;
    XPowersAXP2101 _pmu;
    ExtensionIOXL9555 _exp;
    TouchDrvCST92xx _touch;
    SensorPCF85063 _rtc;
    SensorDRV2605 _drv;

    bool _pmuOk         = false;
    bool _expOk         = false;
    bool _touchOk       = false;
    bool _rtcOk         = false;
    bool _hapticOk      = false;
    bool _sharedSpiInit = false;

    bool _gpsPowered    = false;
    bool _loraPowered   = false;
    bool _sensorPowered = false;
    bool _sdPowered     = false;

    bool _hapticsEnabled    = false;
    bool _drvInStandby      = false;
    uint32_t _drvStandbyAtMs = 0;
    bool _screenAsleep      = false;
    bool _screenHidden      = false;
    const char *_touchModel = "CST92XX";

    // Touch gesture state machine
    bool _touchActive              = false;
    bool _swipeFired               = false;
    bool _touchDragOnly            = false;
    bool _ignoreTouchUntilRelease  = false;
    uint32_t _touchCooldownUntilMs = 0;
    int16_t _touchStartX           = 0;
    int16_t _touchStartY           = 0;
    int16_t _touchLastX            = 0;
    int16_t _touchLastY            = 0;
    uint32_t _touchDownMs          = 0;
    uint32_t _touchLastMs          = 0;
    uint32_t _lastTouchPoll        = 0;

    // Button state
    bool _bootBtnPrev       = true;
    uint32_t _bootBtnEdgeMs = 0;
    bool _wakeOrBackPending = false;
    bool _downBtnPending    = false;
    bool _pwrBtnPending     = false;

    // Software clock fallback if RTC absent/uninitialized
    WatchTime _softBaseTime;
    uint32_t _softBaseMs = 0;

    // Battery telemetry cache + smoothing (AXP2101 gauge jumps under SoftAP/load)
    BatteryInfo _battCache;
    uint32_t _lastBattPollMs = 0;
    float    _battMvEma      = 0.0f;
    float    _battPctEma     = -1.0f;
    int      _battPctShown   = -1;
    bool     _battSmoothInit = false;
    uint8_t  _battBootSamples = 0;
};
