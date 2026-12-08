#include "HardwareManager.h"
#include "BoardConfig.h"

#include <Arduino.h>
#include <Wire.h>
#include <stdlib.h>

namespace {

static volatile bool s_touchIrqFlag = false;

static void IRAM_ATTR touchIsr() {
    s_touchIrqFlag = true;
}

static inline uint8_t bcd2bin(uint8_t v) {
    return static_cast<uint8_t>((v & 0x0F) + ((v >> 4) * 10));
}

static inline uint8_t bin2bcd(uint8_t v) {
    return static_cast<uint8_t>(((v / 10) << 4) | (v % 10));
}

static int mvToBatteryPct(int mv) {
    // Standard 1S LiPo discharge curve (3300mV=0% .. 4180mV=100%)
    if (mv >= 4180) return 100;
    if (mv <= 3300) return 0;
    static const int kMv[]  = {3300, 3500, 3620, 3700, 3760, 3820, 3900, 4000, 4100, 4180};
    static const int kPct[] = {   0,    8,   18,   30,   44,   58,   72,   84,   94,  100};
    for (int i = 0; i < 9; ++i) {
        if (mv >= kMv[i] && mv <= kMv[i + 1]) {
            int num = (mv - kMv[i]) * (kPct[i + 1] - kPct[i]);
            int den = kMv[i + 1] - kMv[i];
            return kPct[i] + num / den;
        }
    }
    return 50;
}

} // namespace

uint8_t HardwareManager::calcWeekday(uint16_t y, uint8_t m, uint8_t d) {
    // Sakamoto's algorithm: 0=Sunday .. 6=Saturday
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return static_cast<uint8_t>((y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7);
}

bool HardwareManager::readI2cRegs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) {
        return false;
    }
    size_t got = Wire.requestFrom(static_cast<int>(addr), static_cast<int>(len));
    if (got != len) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        buf[i] = static_cast<uint8_t>(Wire.read());
    }
    return true;
}

bool HardwareManager::writeI2cRegs(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    for (size_t i = 0; i < len; ++i) {
        Wire.write(buf[i]);
    }
    return Wire.endTransmission(true) == 0;
}

void HardwareManager::writeTouchReg(uint8_t reg, uint8_t val) {
    writeI2cRegs(BoardConfig::I2C_ADDR_TOUCH, reg, &val, 1);
}

bool HardwareManager::initTouch() {
    pinMode(BoardConfig::PIN_TP_RST, OUTPUT);
    pinMode(BoardConfig::PIN_TP_INT, INPUT_PULLUP);

    // Hardware reset CST816T
    digitalWrite(BoardConfig::PIN_TP_RST, LOW);
    delay(15);
    digitalWrite(BoardConfig::PIN_TP_RST, HIGH);
    delay(60);

    // Probe CST816T at 0x15
    uint8_t chipId = 0;
    if (!readI2cRegs(BoardConfig::I2C_ADDR_TOUCH, 0xA7, &chipId, 1)) {
        // Retry once after slightly longer wake delay
        delay(50);
        if (!readI2cRegs(BoardConfig::I2C_ADDR_TOUCH, 0xA7, &chipId, 1)) {
            Serial.println("[HW] CST816T touch not detected at 0x15");
            return false;
        }
    }
    _touchChipId = chipId;

    // Disable auto-sleep while screen is awake so touch stays responsive
    writeTouchReg(0xFE, 0xFF);
    // Interrupt on touch change/report (IRQ_CTL = 0xFA, bit6=EnTouch, bit5=EnChange)
    writeTouchReg(0xFA, 0x60);

    attachInterrupt(BoardConfig::PIN_TP_INT, touchIsr, FALLING);
    Serial.printf("[HW] CST816T Touch OK (addr=0x15, ChipID=0x%02X)\n", _touchChipId);
    return true;
}

bool HardwareManager::initRtc() {
    uint8_t ctrl1 = 0;
    if (!readI2cRegs(BoardConfig::I2C_ADDR_RTC, 0x00, &ctrl1, 1)) {
        Serial.println("[HW] PCF85063 RTC not detected at 0x51");
        return false;
    }
    // Ensure oscillator is running (STOP bit5 = 0, 24h mode bit1 = 0)
    if (ctrl1 & 0x22) {
        uint8_t clean = static_cast<uint8_t>(ctrl1 & ~0x22);
        writeI2cRegs(BoardConfig::I2C_ADDR_RTC, 0x00, &clean, 1);
    }

    _rtcOk = true;

    // Check if RTC lost power (OS bit7 in seconds reg 0x04) or year is invalid
    WatchDateTime dt = getDateTime();
    uint8_t secReg = 0;
    readI2cRegs(BoardConfig::I2C_ADDR_RTC, 0x04, &secReg, 1);
    if ((secReg & 0x80) || dt.year < 2024 || dt.year > 2099 || dt.month < 1 || dt.month > 12) {
        WatchDateTime def;
        def.year    = 2026;
        def.month   = 12;
        def.day     = 3;
        def.hour    = 20;
        def.minute  = 30;
        def.second  = 0;
        def.weekday = calcWeekday(def.year, def.month, def.day);
        setDateTime(def);
        Serial.println("[HW] PCF85063 RTC initialized to default 2026-12-03 20:30:00");
    }
    Serial.println("[HW] PCF85063 RTC OK (addr=0x51)");
    return true;
}

bool HardwareManager::initImuSleep() {
    // Probe QMI8658C at 0x6B (or alternate 0x6A) and put sensors into low-power sleep
    const uint8_t addrs[2] = {BoardConfig::I2C_ADDR_IMU, 0x6A};
    for (uint8_t a : addrs) {
        uint8_t who = 0;
        if (readI2cRegs(a, 0x00, &who, 1) && who == 0x05) {
            _imuAddr   = a;
            _imuWhoAmI = who;
            uint8_t zero = 0x00;
            writeI2cRegs(a, 0x08, &zero, 1); // CTRL7 = 0x00 -> accel & gyro OFF (low power)
            Serial.printf("[HW] QMI8658C IMU found (addr=0x%02X, WHO=0x%02X) -> SLEEP\n", a, who);
            return true;
        }
    }
    Serial.println("[HW] QMI8658C IMU not found (optional)");
    return false;
}

bool HardwareManager::begin() {
    // 1. Hold battery power latch HIGH immediately on boot
    pinMode(BoardConfig::PIN_SYS_EN, OUTPUT);
    digitalWrite(BoardConfig::PIN_SYS_EN, HIGH);

    // 2. Keep buzzer strictly OFF on boot (silent UI)
    pinMode(BoardConfig::PIN_BUZZER, OUTPUT);
    digitalWrite(BoardConfig::PIN_BUZZER, LOW);

    // 3. Buttons (active LOW). If held at boot, require release before arming click events
    pinMode(BoardConfig::PIN_SYS_OUT, INPUT_PULLUP);
    pinMode(BoardConfig::PIN_BOOT_BTN, INPUT_PULLUP);
    _pwrWaitRelease  = (digitalRead(BoardConfig::PIN_SYS_OUT) == LOW);
    _bootWaitRelease = (digitalRead(BoardConfig::PIN_BOOT_BTN) == LOW);

    // 4. Battery ADC
    analogReadResolution(12);
    analogSetPinAttenuation(BoardConfig::PIN_BAT_ADC, ADC_11db);
    _lastBatSampleMs = 0;
    getPowerTelemetry();

    // 5. Shared I2C bus
    Wire.begin(BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL, BoardConfig::I2C_HZ);
    Wire.setTimeOut(50);

    _fallbackBaseMs = millis();
    _rtcOk   = initRtc();
    _touchOk = initTouch();
    _imuOk   = initImuSleep();

    // 6. Display ST7789V2 240x280 over SPI
    if (!_display.begin()) {
        Serial.println("[HW] Display ST7789V2 init FAILED!");
        return false;
    }
    Serial.println("[HW] Display ST7789V2 240x280 OK");
    return true;
}

bool HardwareManager::readTouchRaw(bool &touched, int16_t &x, int16_t &y) {
    touched = false;
    if (!_touchOk) return false;

    uint8_t buf[6] = {0};
    if (!readI2cRegs(BoardConfig::I2C_ADDR_TOUCH, 0x01, buf, sizeof(buf))) {
        return false;
    }
    uint8_t fingers = buf[1] & 0x0F;
    if (fingers > 0 && fingers <= 2) {
        int16_t rx = static_cast<int16_t>(((buf[2] & 0x0F) << 8) | buf[3]);
        int16_t ry = static_cast<int16_t>(((buf[4] & 0x0F) << 8) | buf[5]);
        if (rx < 0) rx = 0;
        if (rx >= static_cast<int16_t>(BoardConfig::SCREEN_WIDTH))  rx = BoardConfig::SCREEN_WIDTH - 1;
        if (ry < 0) ry = 0;
        if (ry >= static_cast<int16_t>(BoardConfig::SCREEN_HEIGHT)) ry = BoardConfig::SCREEN_HEIGHT - 1;
        touched = true;
        x = rx;
        y = ry;
    }
    return true;
}

void HardwareManager::update() {
    const uint32_t now = millis();

    // PWR / Key2 button on GPIO40 (active LOW)
    const bool pwrLow = (digitalRead(BoardConfig::PIN_SYS_OUT) == LOW);
    if (_pwrWaitRelease) {
        if (!pwrLow) _pwrWaitRelease = false;
    } else {
        if (pwrLow && !_pwrDown) {
            _pwrDown   = true;
            _pwrDownMs = now;
        } else if (pwrLow && _pwrDown) {
            if (now - _pwrDownMs >= 2600) {
                Serial.println("[HW] PWR long press -> powering off");
                powerOff();
            }
        } else if (!pwrLow && _pwrDown) {
            uint32_t held = now - _pwrDownMs;
            _pwrDown = false;
            if (held >= 30 && held < 1500) {
                _pwrClicked = true;
            }
        }
    }

    // BOOT button on GPIO0 (active LOW) — mirrors short-press wake/back/sleep
    const bool bootLow = (digitalRead(BoardConfig::PIN_BOOT_BTN) == LOW);
    if (_bootWaitRelease) {
        if (!bootLow) _bootWaitRelease = false;
    } else {
        if (bootLow && !_bootDown) {
            _bootDown   = true;
            _bootDownMs = now;
        } else if (!bootLow && _bootDown) {
            uint32_t held = now - _bootDownMs;
            _bootDown = false;
            if (held >= 30 && held < 1500) {
                _pwrClicked = true;
            }
        }
    }
}

bool HardwareManager::hasPowerButtonClick() {
    if (_pwrClicked) {
        _pwrClicked = false;
        return true;
    }
    return false;
}

bool HardwareManager::pollTouch(TouchEvent &outEvent) {
    outEvent = {};
    if (!_touchOk) return false;

    const uint32_t now = millis();
    if (now < _touchLockUntil) {
        s_touchIrqFlag = false;
        return false;
    }

    // Read CST816T when IRQ fired, while actively tracking a touch, or when INT pin is LOW
    const bool needRead = s_touchIrqFlag || _touchActive || (digitalRead(BoardConfig::PIN_TP_INT) == LOW);
    if (!needRead) {
        return false;
    }
    s_touchIrqFlag = false;

    bool touched = false;
    int16_t tx = 0, ty = 0;
    if (!readTouchRaw(touched, tx, ty)) {
        // I2C blip during active touch: wait for release timeout
        if (_touchActive && (now - _lastSeenTouch > 45)) {
            touched = false;
        } else {
            return false;
        }
    }

    if (touched) {
        _lastSeenTouch = now;
        if (!_touchActive) {
            _touchActive = true;
            _startX      = tx;
            _startY      = ty;
            _lastX       = tx;
            _lastY       = ty;
            _touchDownMs = now;
        } else {
            _lastX = tx;
            _lastY = ty;
        }
        return false;
    }

    // Finger lifted after active contact (require 22ms release confirm to avoid jitter)
    if (_touchActive && (now - _lastSeenTouch >= 22)) {
        _touchActive = false;
        const int16_t dx = _lastX - _startX;
        const int16_t dy = _lastY - _startY;
        const int16_t adx = static_cast<int16_t>(abs(dx));
        const int16_t ady = static_cast<int16_t>(abs(dy));
        const uint32_t dur = now - _touchDownMs;

        // Ignore ultra-brief 1-sample electrical glitches
        if (dur < 12 && adx < 18 && ady < 18) {
            return false;
        }

        outEvent.dx = dx;
        outEvent.dy = dy;
        outEvent.x  = _lastX;
        outEvent.y  = _lastY;

        constexpr int16_t SWIPE_THRESH = 28;
        if (adx >= SWIPE_THRESH || ady >= SWIPE_THRESH) {
            if (ady >= adx) {
                outEvent.type = (dy < 0) ? GestureType::SWIPE_UP : GestureType::SWIPE_DOWN;
            } else {
                outEvent.type = (dx < 0) ? GestureType::SWIPE_LEFT : GestureType::SWIPE_RIGHT;
            }
            _touchLockUntil = now + 110;
        } else {
            outEvent.type = GestureType::TAP;
            outEvent.x    = _startX;
            outEvent.y    = _startY;
            _touchLockUntil = now + 90;
        }
        return true;
    }
    return false;
}

bool HardwareManager::isTouchHeld(int16_t &x, int16_t &y) {
    if (!_touchOk) return false;
    bool touched = false;
    int16_t tx = 0, ty = 0;
    if (readTouchRaw(touched, tx, ty) && touched) {
        x = tx;
        y = ty;
        return true;
    }
    return false;
}

void HardwareManager::consumeTouchUntilRelease(uint32_t maxWaitMs) {
    uint32_t start = millis();
    int16_t x = 0, y = 0;
    while (millis() - start < maxWaitMs) {
        if (!isTouchHeld(x, y)) break;
        delay(10);
    }
    _touchActive    = false;
    s_touchIrqFlag  = false;
    _touchLockUntil = millis() + 140;
}

WatchDateTime HardwareManager::getDateTime() {
    if (_rtcOk) {
        uint8_t regs[7] = {0};
        if (readI2cRegs(BoardConfig::I2C_ADDR_RTC, 0x04, regs, sizeof(regs))) {
            WatchDateTime dt;
            dt.second  = bcd2bin(regs[0] & 0x7F);
            dt.minute  = bcd2bin(regs[1] & 0x7F);
            dt.hour    = bcd2bin(regs[2] & 0x3F);
            dt.day     = bcd2bin(regs[3] & 0x3F);
            dt.weekday = regs[4] & 0x07;
            dt.month   = bcd2bin(regs[5] & 0x1F);
            dt.year    = static_cast<uint16_t>(2000 + bcd2bin(regs[6]));
            if (dt.month >= 1 && dt.month <= 12 && dt.day >= 1 && dt.day <= 31 &&
                dt.hour < 24 && dt.minute < 60 && dt.second < 60) {
                dt.weekday = calcWeekday(dt.year, dt.month, dt.day);
                return dt;
            }
        }
    }

    // Monotonic software fallback
    uint32_t elapsedSec = (millis() - _fallbackBaseMs) / 1000;
    WatchDateTime dt = _fallbackDt;
    uint32_t totalSec = dt.hour * 3600u + dt.minute * 60u + dt.second + elapsedSec;
    dt.second = static_cast<uint8_t>(totalSec % 60u);
    dt.minute = static_cast<uint8_t>((totalSec / 60u) % 60u);
    dt.hour   = static_cast<uint8_t>((totalSec / 3600u) % 24u);
    dt.weekday = calcWeekday(dt.year, dt.month, dt.day);
    return dt;
}

void HardwareManager::setDateTime(const WatchDateTime &dtIn) {
    WatchDateTime dt = dtIn;
    if (dt.year < 2000) dt.year = 2000;
    if (dt.year > 2099) dt.year = 2099;
    if (dt.month < 1) dt.month = 1;
    if (dt.month > 12) dt.month = 12;
    if (dt.day < 1) dt.day = 1;
    if (dt.day > 31) dt.day = 31;
    dt.weekday = calcWeekday(dt.year, dt.month, dt.day);

    _fallbackDt     = dt;
    _fallbackBaseMs = millis();

    if (_rtcOk) {
        uint8_t regs[7];
        regs[0] = bin2bcd(dt.second) & 0x7F; // Clear OS flag
        regs[1] = bin2bcd(dt.minute) & 0x7F;
        regs[2] = bin2bcd(dt.hour)   & 0x3F;
        regs[3] = bin2bcd(dt.day)    & 0x3F;
        regs[4] = dt.weekday & 0x07;
        regs[5] = bin2bcd(dt.month)  & 0x1F;
        regs[6] = bin2bcd(static_cast<uint8_t>(dt.year - 2000));
        writeI2cRegs(BoardConfig::I2C_ADDR_RTC, 0x04, regs, sizeof(regs));
    }
}

PowerTelemetry HardwareManager::getPowerTelemetry() {
    const uint32_t now = millis();
    if (_lastBatSampleMs != 0 && (now - _lastBatSampleMs < 1500)) {
        return _pwrCache;
    }
    _lastBatSampleMs = now;

    uint32_t sumMv = 0;
    constexpr int SAMPLES = 8;
    for (int i = 0; i < SAMPLES; ++i) {
        sumMv += analogReadMilliVolts(BoardConfig::PIN_BAT_ADC);
    }
    float avgPinMv = static_cast<float>(sumMv) / SAMPLES;
    int batMv = static_cast<int>(avgPinMv * BoardConfig::BAT_ADC_MULT + 0.5f);

    _pwrCache.batteryMv      = batMv;
    _pwrCache.batteryPresent = (batMv >= 2800 && batMv <= 4550);
    _pwrCache.usbPowered     = (batMv >= 4210 || batMv < 2800);
    _pwrCache.batteryPercent = _pwrCache.batteryPresent ? mvToBatteryPct(batMv) : 100;
    return _pwrCache;
}

void HardwareManager::timerAlertBeep(bool enabled) {
    if (!enabled) return;
    // Two brief crisp 2.2 kHz pulses ONLY on countdown timer completion
    for (int pulse = 0; pulse < 2; ++pulse) {
        const uint32_t endUs = micros() + 90000; // 90 ms
        while (static_cast<int32_t>(endUs - micros()) > 0) {
            digitalWrite(BoardConfig::PIN_BUZZER, HIGH);
            delayMicroseconds(220);
            digitalWrite(BoardConfig::PIN_BUZZER, LOW);
            delayMicroseconds(220);
        }
        digitalWrite(BoardConfig::PIN_BUZZER, LOW);
        if (pulse == 0) delay(90);
    }
}

void HardwareManager::enterScreenSleep() {
    if (_screenSleeping) return;
    _screenSleeping = true;
    _display.sleep();
    if (_touchOk) {
        // Enable CST816T low-power auto-sleep; finger touch still triggers TP_INT to wake
        writeTouchReg(0xFE, 0x00);
    }
    _touchActive   = false;
    s_touchIrqFlag = false;
}

void HardwareManager::wakeScreen() {
    if (!_screenSleeping) return;
    _screenSleeping = false;
    _display.wakeup();
    if (_touchOk) {
        writeTouchReg(0xFE, 0xFF);
    }
    consumeTouchUntilRelease(180);
}

void HardwareManager::powerOff() {
    _display.sleep();
    digitalWrite(BoardConfig::PIN_BUZZER, LOW);
    delay(60);
    // Release battery power latch (on USB power this simply turns display off & waits)
    digitalWrite(BoardConfig::PIN_SYS_EN, LOW);
    delay(200);
    // If still running (USB connected), enter screen sleep cleanly
    _screenSleeping = true;
}

void HardwareManager::scanI2cToSerial() {
    Serial.printf("I2CSCAN SDA=%d SCL=%d\n", BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL);
    int found = 0;
    for (uint8_t addr = 0x08; addr <= 0x77; ++addr) {
        Wire.beginTransmission(addr);
        uint8_t err = Wire.endTransmission(true);
        if (err == 0) {
            const char *label = "UNKNOWN";
            if (addr == 0x15) label = "CST816T_TOUCH";
            else if (addr == 0x51) label = "PCF85063_RTC";
            else if (addr == 0x6B || addr == 0x6A) label = "QMI8658_IMU";
            Serial.printf("  FOUND 0x%02X (%s)\n", addr, label);
            found++;
        }
    }
    Serial.printf("I2CSCAN DONE count=%d\n", found);
}
