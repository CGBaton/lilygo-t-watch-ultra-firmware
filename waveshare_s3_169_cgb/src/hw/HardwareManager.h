#pragma once

#include <stdint.h>
#include "DisplayST7789.h"

enum class GestureType : uint8_t {
    NONE = 0,
    TAP,
    SWIPE_UP,
    SWIPE_DOWN,
    SWIPE_LEFT,
    SWIPE_RIGHT,
};

struct TouchEvent {
    GestureType type  = GestureType::NONE;
    int16_t     x     = 0;
    int16_t     y     = 0;
    int16_t     dx    = 0;
    int16_t     dy    = 0;
};

struct WatchDateTime {
    uint16_t year    = 2026;
    uint8_t  month   = 12;
    uint8_t  day     = 3;
    uint8_t  hour    = 20;
    uint8_t  minute  = 30;
    uint8_t  second  = 0;
    uint8_t  weekday = 4; // 0=Sun..6=Sat
};

struct PowerTelemetry {
    int   batteryPercent = 100;
    int   batteryMv      = 4100;
    bool  batteryPresent = false;
    bool  usbPowered     = true;
};

class HardwareManager {
public:
    bool begin();

    DisplayST7789 &display() { return _display; }

    // Input & power polling
    void update();
    bool pollTouch(TouchEvent &outEvent);
    bool isTouchHeld(int16_t &x, int16_t &y);
    void consumeTouchUntilRelease(uint32_t maxWaitMs = 250);
    bool hasPowerButtonClick();

    // RTC (PCF85063ATL on I2C 0x51)
    bool hasRtc() const { return _rtcOk; }
    bool hasTouch() const { return _touchOk; }
    bool hasImu() const { return _imuOk; }
    uint8_t touchChipId() const { return _touchChipId; }
    uint8_t imuWhoAmI() const { return _imuWhoAmI; }
    WatchDateTime getDateTime();
    void setDateTime(const WatchDateTime &dt);
    static uint8_t calcWeekday(uint16_t y, uint8_t m, uint8_t d);

    // Battery ADC (GPIO1, 3x divider)
    PowerTelemetry getPowerTelemetry();

    // Silent UI (no haptic/beep on touch); optional short alert ONLY on countdown finish
    void timerAlertBeep(bool enabled);

    // Screen sleep / wake & hardware power-off
    void enterScreenSleep();
    void wakeScreen();
    bool isScreenSleeping() const { return _screenSleeping; }
    void powerOff();

    // Serial diagnostic helper
    void scanI2cToSerial();

private:
    bool initTouch();
    bool initRtc();
    bool initImuSleep();
    bool readTouchRaw(bool &touched, int16_t &x, int16_t &y);
    void writeTouchReg(uint8_t reg, uint8_t val);
    bool readI2cRegs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len);
    bool writeI2cRegs(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len);

    DisplayST7789 _display;
    bool    _touchOk        = false;
    bool    _rtcOk          = false;
    bool    _imuOk          = false;
    uint8_t _touchChipId    = 0;
    uint8_t _imuWhoAmI      = 0;
    uint8_t _imuAddr        = 0;
    bool    _screenSleeping = false;

    // Touch gesture recognizer state
    bool     _touchActive    = false;
    int16_t  _startX         = 0;
    int16_t  _startY         = 0;
    int16_t  _lastX          = 0;
    int16_t  _lastY          = 0;
    uint32_t _touchDownMs    = 0;
    uint32_t _lastSeenTouch  = 0;
    uint32_t _touchLockUntil = 0;

    // Button state (SYS_OUT PWR key + BOOT key)
    bool     _pwrWaitRelease  = false;
    bool     _pwrDown         = false;
    uint32_t _pwrDownMs       = 0;
    bool     _bootWaitRelease = false;
    bool     _bootDown        = false;
    uint32_t _bootDownMs      = 0;
    bool     _pwrClicked      = false;

    // Battery ADC cache
    PowerTelemetry _pwrCache;
    uint32_t       _lastBatSampleMs = 0;

    // Fallback software clock if RTC is absent
    WatchDateTime  _fallbackDt;
    uint32_t       _fallbackBaseMs = 0;
};
