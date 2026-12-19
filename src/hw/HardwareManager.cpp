#include "HardwareManager.h"
#include "BoardConfig.h"

#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <WiFi.h>
#include <RadioLib.h>
#include <time.h>
#include <sys/time.h>

namespace {

static volatile bool s_touchIrqFlag = false;
static volatile bool s_pmuIrqFlag   = false;

static void IRAM_ATTR touchIsr() {
    s_touchIrqFlag = true;
}

static void IRAM_ATTR pmuIsr() {
    s_pmuIrqFlag = true;
}

static uint8_t daysInMonth(uint16_t y, uint8_t m) {
    static const uint8_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 30;
    uint8_t d = kDays[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) {
        d = 29;
    }
    return d;
}

} // namespace

HardwareManager::HardwareManager() {
    _softBaseTime.year   = 2026;
    _softBaseTime.month  = 12;
    _softBaseTime.day    = 3;
    _softBaseTime.hour   = 12;
    _softBaseTime.minute = 0;
    _softBaseTime.second = 0;
    _softBaseTime.weekday = calcWeekday(2026, 12, 3);
}

uint8_t HardwareManager::calcWeekday(uint16_t y, uint8_t m, uint8_t d) {
    static const uint8_t t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return static_cast<uint8_t>((y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7);
}

bool HardwareManager::begin() {
    Serial.println("[HW] Booting LilyGO T-Watch Ultra (CGB Firmware)...");

    // Ensure Wi-Fi starts strictly OFF at boot to save battery
    WiFi.persistent(false);
    WiFi.mode(WIFI_OFF);

    if (psramFound()) {
        Serial.printf("[HW] PSRAM OK: %u bytes free\n", ESP.getFreePsram());
    } else {
        Serial.println("[HW] WARNING: PSRAM not detected!");
    }

    // Deselect shared SPI peripherals so bus stays clean
    const int sharedCsPins[] = {
        BoardConfig::PIN_NFC_CS,
        BoardConfig::PIN_SD_CS,
        BoardConfig::PIN_LORA_CS,
        BoardConfig::PIN_LORA_RST
    };
    for (int pin : sharedCsPins) {
        pinMode(pin, OUTPUT);
        digitalWrite(pin, HIGH);
    }

    // Boot / User button (GPIO 0, active LOW)
    pinMode(BoardConfig::PIN_BOOT_BTN, INPUT_PULLUP);

    // Initialize shared I2C bus (SDA=3, SCL=2)
    Wire.begin(BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL, BoardConfig::I2C_FREQ_HZ);
    delay(10);

    // 1. PMU first: powers ALDO2 (3.3V Display rail); keeps radio/GPS/sensor rails OFF
    _pmuOk = initPMU();
    Serial.printf("[HW] AXP2101 PMU: %s\n", _pmuOk ? "OK" : "FAIL");

    // 2. XL9555 IO Expander: DISP_EN, TOUCH_RST, DRV_EN, LORA_RF_SW
    _expOk = initExpander();
    Serial.printf("[HW] XL9555 Expander: %s\n", _expOk ? "OK" : "FAIL");
    delay(20);

    // 3. CO5300 QSPI AMOLED Display (410x502)
    bool dispOk = _display.begin();
    Serial.printf("[HW] CO5300 AMOLED: %s (%ux%u)\n", dispOk ? "OK" : "FAIL",
                  _display.width(), _display.height());

    // 4. CST9220/9217 Capacitive Touch
    _touchOk = initTouch();
    Serial.printf("[HW] CST92XX Touch: %s\n", _touchOk ? "OK" : "FAIL");

    // 5. PCF85063A RTC
    _rtcOk = initRTC();
    Serial.printf("[HW] PCF85063A RTC: %s\n", _rtcOk ? "OK" : "FAIL");

    // 6. DRV2605 Haptic Driver
    _hapticOk = initHaptic();
    Serial.printf("[HW] DRV2605 Haptic: %s\n", _hapticOk ? "OK" : "FAIL");

    // Log detected I2C devices on boot
    uint8_t addrs[24];
    int nDev = scanI2cDevices(addrs, 24);
    Serial.printf("[HW] I2C Scan (%d devices):", nDev);
    for (int i = 0; i < nDev; ++i) {
        Serial.printf(" 0x%02X", addrs[i]);
    }
    Serial.println();

    updateBatteryCache();
    _softBaseMs = millis();

    return dispOk;
}

bool HardwareManager::initPMU() {
    if (!_pmu.begin(Wire, AXP2101_SLAVE_ADDRESS, BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL)) {
        return false;
    }

    // Power Display rail (ALDO2 = 3.3V) — mandatory for CO5300 AMOLED
    _pmu.setALDO2Voltage(3300);
    _pmu.enableALDO2();

    // Pre-configure on-demand rail voltages, but keep ALL radios/GPS/sensors OFF at boot
    _pmu.setALDO3Voltage(3300); // SX1262 LoRa 3.3V
    _pmu.setALDO4Voltage(1800); // BHI260AP Sensor Hub 1.8V
    _pmu.setBLDO1Voltage(3300); // U-Blox GPS 3.3V

    _pmu.disableALDO1(); // SDCard
    _pmu.disableALDO3(); // LoRa OFF at boot
    _pmu.disableALDO4(); // BHI260 OFF at boot
    _pmu.disableBLDO1(); // GPS OFF at boot
    _pmu.disableBLDO2(); // Speaker
    _pmu.disableDLDO1(); // NFC
    _pmu.disableDC2();
    _pmu.disableDC3();
    _pmu.disableDC4();
    _pmu.disableDC5();
    _pmu.disableCPUSLDO();

    // RTC backup battery charging (3.3V)
    _pmu.setButtonBatteryChargeVoltage(3300);
    _pmu.enableButtonBatteryCharge();

    // Safe charging configuration (<500mA per LilyGO recommendation)
    _pmu.setChargeTargetVoltage(XPOWERS_AXP2101_CHG_VOL_4V2);
    _pmu.setChargerConstantCurr(XPOWERS_AXP2101_CHG_CUR_300MA);

    // Enable ADC telemetry
    _pmu.enableBattVoltageMeasure();
    _pmu.enableVbusVoltageMeasure();
    _pmu.enableSystemVoltageMeasure();
    _pmu.enableTemperatureMeasure();
    _pmu.enableBattDetection();

    // Power key timings: short press wakes/acts, 6s hold shuts down
    _pmu.setPowerKeyPressOnTime(XPOWERS_POWERON_1S);
    _pmu.setPowerKeyPressOffTime(XPOWERS_POWEROFF_6S);

    // Configure PMU IRQs
    _pmu.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
    _pmu.enableIRQ(
        XPOWERS_AXP2101_PKEY_SHORT_IRQ |
        XPOWERS_AXP2101_VBUS_INSERT_IRQ |
        XPOWERS_AXP2101_VBUS_REMOVE_IRQ |
        XPOWERS_AXP2101_BAT_CHG_START_IRQ |
        XPOWERS_AXP2101_BAT_CHG_DONE_IRQ
    );
    _pmu.clearIrqStatus();

    pinMode(BoardConfig::PIN_PMU_INT, INPUT_PULLUP);
    attachInterrupt(BoardConfig::PIN_PMU_INT, pmuIsr, FALLING);

    return true;
}

bool HardwareManager::initExpander() {
    if (!_exp.begin(Wire, BoardConfig::I2C_ADDR_XL9555, BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL)) {
        return false;
    }

    const uint8_t outPins[] = {
        BoardConfig::EXP_DRV_EN,
        BoardConfig::EXP_DISP_EN,
        BoardConfig::EXP_TOUCH_RST,
        BoardConfig::EXP_LORA_RF_SW
    };
    for (uint8_t pin : outPins) {
        _exp.pinMode(pin, OUTPUT);
        _exp.digitalWrite(pin, HIGH);
        delay(2);
    }
    _exp.pinMode(BoardConfig::EXP_SD_DET, INPUT);
    return true;
}

bool HardwareManager::initTouch() {
    if (_expOk) {
        _exp.digitalWrite(BoardConfig::EXP_TOUCH_RST, LOW);
        delay(20);
        _exp.digitalWrite(BoardConfig::EXP_TOUCH_RST, HIGH);
        delay(60);
    }

    uint8_t touchAddr = BoardConfig::I2C_ADDR_TOUCH_ALT;
    Wire.beginTransmission(BoardConfig::I2C_ADDR_TOUCH_PRI);
    if (Wire.endTransmission() == 0) {
        touchAddr = BoardConfig::I2C_ADDR_TOUCH_PRI;
    }

    _touch.setPins(-1, BoardConfig::PIN_TP_INT);
    if (!_touch.begin(Wire, touchAddr, BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL)) {
        return false;
    }

    _touchModel = _touch.getModelName();
    Serial.printf("[HW] Touch model: %s @ 0x%02X\n", _touchModel, touchAddr);

    pinMode(BoardConfig::PIN_TP_INT, INPUT_PULLUP);
    attachInterrupt(BoardConfig::PIN_TP_INT, touchIsr, FALLING);
    return true;
}

bool HardwareManager::initRTC() {
    if (!_rtc.begin(Wire, BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL)) {
        return false;
    }
    _rtc.setClockOutput(SensorPCF85063::CLK_LOW);

    RTC_DateTime dt = _rtc.getDateTime();
    if (dt.getYear() < 2024 || dt.getYear() > 2099 ||
        dt.getMonth() < 1 || dt.getMonth() > 12 ||
        dt.getDay() < 1 || dt.getDay() > 31) {
        WatchTime defTime;
        char monStr[4] = {0};
        int day = 3, year = 2026, hh = 0, mm = 0, ss = 0;
        if (sscanf(__DATE__, "%3s %d %d", monStr, &day, &year) == 3) {
            static const char *kMonNames = "JanFebMarAprMayJunJulAugSepOctNovDec";
            const char *p = strstr(kMonNames, monStr);
            if (p) {
                defTime.month = static_cast<uint8_t>((p - kMonNames) / 3 + 1);
                defTime.day   = static_cast<uint8_t>(day);
                defTime.year  = static_cast<uint16_t>(year);
            }
        }
        if (sscanf(__TIME__, "%d:%d:%d", &hh, &mm, &ss) == 3) {
            defTime.hour   = static_cast<uint8_t>(hh);
            defTime.minute = static_cast<uint8_t>(mm);
            defTime.second = static_cast<uint8_t>(ss);
        }
        setTime(defTime);
    } else {
        _rtc.hwClockRead();
    }
    return true;
}

bool HardwareManager::initHaptic() {
    if (!_drv.begin(Wire, BoardConfig::PIN_I2C_SDA, BoardConfig::PIN_I2C_SCL)) {
        return false;
    }
    _drv.selectLibrary(1);
    setHapticStandby();
    return true;
}

void HardwareManager::setHapticStandby() {
    if (!_hapticOk && _drvInStandby) return;
    _drv.stop();
    // DRV2605 MODE register bit 6 (0x40) = low-power STANDBY (<5uA)
    _drv.setMode(0x40);
    _drvInStandby = true;
    _drvStandbyAtMs = 0;
}

void HardwareManager::ensureSharedSpi() {
    if (!_sharedSpiInit) {
        pinMode(BoardConfig::PIN_NFC_CS, OUTPUT);
        digitalWrite(BoardConfig::PIN_NFC_CS, HIGH);
        pinMode(BoardConfig::PIN_SD_CS, OUTPUT);
        digitalWrite(BoardConfig::PIN_SD_CS, HIGH);
        pinMode(BoardConfig::PIN_LORA_CS, OUTPUT);
        digitalWrite(BoardConfig::PIN_LORA_CS, HIGH);
        SPI.begin(BoardConfig::PIN_SPI_SCK, BoardConfig::PIN_SPI_MISO, BoardConfig::PIN_SPI_MOSI);
        _sharedSpiInit = true;
    }
}

bool HardwareManager::setGpsPower(bool on) {
    if (!_pmuOk) return false;
    if (on == _gpsPowered) return true;

    if (on) {
        _pmu.setBLDO1Voltage(3300);
        _pmu.enableBLDO1();
        delay(20);
        Serial1.begin(BoardConfig::GPS_BAUD, SERIAL_8N1, BoardConfig::PIN_GPS_RX, BoardConfig::PIN_GPS_TX);
        _gpsPowered = true;
        Serial.println("[HW] GPS Power ON (BLDO1=3.3V, UART1=38400)");
    } else {
        Serial1.end();
        _pmu.disableBLDO1();
        pinMode(BoardConfig::PIN_GPS_RX, OPEN_DRAIN);
        pinMode(BoardConfig::PIN_GPS_TX, OPEN_DRAIN);
        pinMode(BoardConfig::PIN_GPS_PPS, OPEN_DRAIN);
        _gpsPowered = false;
        Serial.println("[HW] GPS Power OFF");
    }
    return true;
}

bool HardwareManager::setLoraPower(bool on) {
    if (!_pmuOk) return false;
    if (on == _loraPowered) return true;

    if (on) {
        ensureSharedSpi();
        if (_expOk) {
            _exp.pinMode(BoardConfig::EXP_LORA_RF_SW, OUTPUT);
            _exp.digitalWrite(BoardConfig::EXP_LORA_RF_SW, HIGH); // Built-in LoRa antenna
        }
        _pmu.setALDO3Voltage(3300);
        _pmu.enableALDO3();
        delay(20);
        _loraPowered = true;
        Serial.println("[HW] LoRa Power ON (ALDO3=3.3V, RF_SW=INT)");
    } else {
        pinMode(BoardConfig::PIN_LORA_CS, OUTPUT);
        digitalWrite(BoardConfig::PIN_LORA_CS, HIGH);
        _pmu.disableALDO3();
        _loraPowered = false;
        Serial.println("[HW] LoRa Power OFF");
    }
    return true;
}

bool HardwareManager::setSensorPower(bool on) {
    if (!_pmuOk) return false;
    if (on == _sensorPowered) return true;

    if (on) {
        _pmu.setALDO4Voltage(1800);
        _pmu.enableALDO4();
        delay(25);
        _sensorPowered = true;
        Serial.println("[HW] Sensor Hub Power ON (ALDO4=1.8V)");
    } else {
        _pmu.disableALDO4();
        _sensorPowered = false;
        Serial.println("[HW] Sensor Hub Power OFF");
    }
    return true;
}

bool HardwareManager::isSdCardInserted() {
    if (!_expOk) return false;
    // Active-LOW card detect switch on XL9555 P10
    return (_exp.digitalRead(BoardConfig::EXP_SD_DET) == LOW);
}

bool HardwareManager::setSdPower(bool on) {
    if (!_pmuOk) return false;
    if (on == _sdPowered) return true;

    if (on) {
        ensureSharedSpi();
        // Keep LoRa & NFC chip selects strictly HIGH before touching SD on shared SPI
        pinMode(BoardConfig::PIN_LORA_CS, OUTPUT);
        digitalWrite(BoardConfig::PIN_LORA_CS, HIGH);
        pinMode(BoardConfig::PIN_NFC_CS, OUTPUT);
        digitalWrite(BoardConfig::PIN_NFC_CS, HIGH);
        pinMode(BoardConfig::PIN_SD_CS, OUTPUT);
        digitalWrite(BoardConfig::PIN_SD_CS, HIGH);

        _pmu.setALDO1Voltage(3300);
        _pmu.enableALDO1();
        delay(25);
        _sdPowered = true;
        Serial.println("[HW] SD Card Power ON (ALDO1=3.3V)");
    } else {
        pinMode(BoardConfig::PIN_SD_CS, OUTPUT);
        digitalWrite(BoardConfig::PIN_SD_CS, HIGH);
        _pmu.disableALDO1();
        _sdPowered = false;
        Serial.println("[HW] SD Card Power OFF");
    }
    return true;
}

int HardwareManager::scanI2cDevices(uint8_t *outAddrs, int maxCount) {
    int found = 0;
    for (uint8_t addr = 0x08; addr <= 0x77; ++addr) {
        Wire.beginTransmission(addr);
        if (Wire.endTransmission() == 0) {
            if (outAddrs && found < maxCount) {
                outAddrs[found] = addr;
            }
            found++;
        }
    }
    return found;
}

void HardwareManager::probeOptionalPeripherals() {
    Serial.println("[PROBE] Probing optional peripherals (all powered OFF afterward)...");

    // 1. ESP32-S3 Wi-Fi STA init probe -> immediately OFF
    WiFi.persistent(false);
    bool wifiOk = WiFi.mode(WIFI_STA);
    String mac = WiFi.macAddress();
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_OFF);
    Serial.printf("[PROBE] Wi-Fi STA: %s (MAC=%s) -> OFF\n", wifiOk ? "OK" : "FAIL", mac.c_str());

    // 2. BHI260AP IMU probe (ALDO4 = 1.8V -> I2C 0x28 ACK -> OFF)
    bool bhiOk = false;
    if (setSensorPower(true)) {
        delay(20);
        Wire.beginTransmission(BoardConfig::I2C_ADDR_BHI260);
        bhiOk = (Wire.endTransmission() == 0);
        uint8_t addrs[24];
        int nDev = scanI2cDevices(addrs, 24);
        Serial.printf("[PROBE] BHI260AP @ 0x28: %s (I2C w/ALDO4=%d devs:", bhiOk ? "OK" : "NOT FOUND", nDev);
        for (int i = 0; i < nDev; ++i) Serial.printf(" 0x%02X", addrs[i]);
        Serial.println(") -> OFF");
        setSensorPower(false);
    }

    // 3. SX1262 LoRa probe (ALDO3 = 3.3V + RF_SW HIGH -> SPI init -> sleep -> OFF)
    if (setLoraPower(true)) {
        Module probeMod(BoardConfig::PIN_LORA_CS,
                        BoardConfig::PIN_LORA_IRQ,
                        BoardConfig::PIN_LORA_RST,
                        BoardConfig::PIN_LORA_BUSY,
                        SPI);
        SX1262 probeRadio(&probeMod);
        int st = probeRadio.begin(433.0f, 125.0f, 9, 7, 0x12, 10, 8, 1.8f, false);
        const char *tcxoNote = "1.8V";
        if (st != RADIOLIB_ERR_NONE) {
            st = probeRadio.begin(433.0f, 125.0f, 9, 7, 0x12, 10, 8, 1.6f, false);
            tcxoNote = "1.6V";
        }
        if (st != RADIOLIB_ERR_NONE) {
            st = probeRadio.begin(433.0f, 125.0f, 9, 7, 0x12, 10, 8, 0.0f, false);
            tcxoNote = "XTAL";
        }
        if (st == RADIOLIB_ERR_NONE) {
            probeRadio.setDio2AsRfSwitch(true);
            probeRadio.sleep(false);
            Serial.printf("[PROBE] SX1262 LoRa: OK (TCXO=%s) -> OFF\n", tcxoNote);
        } else {
            Serial.printf("[PROBE] SX1262 LoRa: FAIL (err=%d) -> OFF\n", st);
        }
        setLoraPower(false);
    }

    // 4. U-Blox GPS UART1 probe (BLDO1 = 3.3V, 38400 baud -> listen 350ms -> OFF)
    if (setGpsPower(true)) {
        uint32_t t0 = millis();
        int rxBytes = 0;
        bool sawDollar = false;
        while (millis() - t0 < 350) {
            while (Serial1.available() > 0) {
                int ch = Serial1.read();
                rxBytes++;
                if (ch == '$') sawDollar = true;
            }
            delay(5);
        }
        Serial.printf("[PROBE] GPS UART1 (38400): %s (%d bytes, NMEA=%s) -> OFF\n",
                      rxBytes > 0 ? "OK" : "IDLE", rxBytes, sawDollar ? "YES" : "NO");
        setGpsPower(false);
    }
}

void HardwareManager::hapticTick(uint8_t effect) {
    // Tap haptics are disabled by default to save battery
    if (!_hapticOk || !_hapticsEnabled) {
        return;
    }
    hapticAlert(effect);
}

void HardwareManager::hapticAlert(uint8_t effect) {
    if (!_hapticOk) {
        return;
    }
    if (_drvInStandby) {
        _drv.setMode(SensorDRV2605::MODE_INTTRIG);
        _drvInStandby = false;
    }
    _drv.setWaveform(0, effect);
    _drv.setWaveform(1, 0);
    _drv.run();
    _drvStandbyAtMs = millis() + 350;
}

void HardwareManager::update() {
    const uint32_t now = millis();

    // Return DRV2605 to low-power standby once alert waveform completes
    if (_hapticOk && !_drvInStandby && _drvStandbyAtMs != 0 &&
        static_cast<int32_t>(now - _drvStandbyAtMs) >= 0) {
        setHapticStandby();
    }

    if (_pmuOk && s_pmuIrqFlag) {
        s_pmuIrqFlag = false;
        _pmu.getIrqStatus();
        if (_pmu.isPekeyShortPressIrq()) {
            _pwrBtnPending = true;
            _wakeOrBackPending = true;
        }
        _pmu.clearIrqStatus();
        updateBatteryCache();
    }

    bool btnState = digitalRead(BoardConfig::PIN_BOOT_BTN);
    if (!btnState && _bootBtnPrev && (now - _bootBtnEdgeMs > 220)) {
        _bootBtnEdgeMs = now;
        _downBtnPending = true;
        _wakeOrBackPending = true;
    }
    _bootBtnPrev = btnState;

    // Awake: 2.5s (smooth %). Asleep: 30s — PMU I2C is not free, and the panel
    // is off so UI does not need frequent gauge updates.
    const uint32_t battPeriod = _screenAsleep ? 30000UL : 2500UL;
    if (now - _lastBattPollMs >= battPeriod) {
        _lastBattPollMs = now;
        updateBatteryCache();
    }
}

bool HardwareManager::consumeDownButton() {
    if (_downBtnPending) {
        _downBtnPending = false;
        _wakeOrBackPending = _pwrBtnPending;
        return true;
    }
    return false;
}

bool HardwareManager::consumePwrButton() {
    if (_pwrBtnPending) {
        _pwrBtnPending = false;
        _wakeOrBackPending = _downBtnPending;
        return true;
    }
    return false;
}

bool HardwareManager::consumeWakeOrBackButton() {
    if (_wakeOrBackPending) {
        _wakeOrBackPending = false;
        _downBtnPending = false;
        _pwrBtnPending = false;
        return true;
    }
    return false;
}

void HardwareManager::consumeTouchUntilRelease(uint32_t cooldownMs) {
    if (_touchActive) {
        _ignoreTouchUntilRelease = true;
    }
    _swipeFired = true;
    _touchCooldownUntilMs = millis() + cooldownMs;
}

bool HardwareManager::pollTouch(TouchEvent &outEvent) {
    outEvent = TouchEvent{};
    if (!_touchOk) {
        return false;
    }

    const uint32_t now = millis();

    bool irqEdge = s_touchIrqFlag;
    bool irqLow  = (digitalRead(BoardConfig::PIN_TP_INT) == LOW) && (now - _lastTouchPoll >= 10);
    bool shouldQuery = irqEdge || irqLow;

    if (!shouldQuery) {
        if (_touchActive && (now - _touchLastMs > 160)) {
            _touchActive = false;
            if (_ignoreTouchUntilRelease) {
                _ignoreTouchUntilRelease = false;
                _swipeFired = false;
                return false;
            }
            outEvent.x = _touchLastX;
            outEvent.y = _touchLastY;
            outEvent.startX = _touchStartX;
            outEvent.startY = _touchStartY;
            outEvent.fingers = 1;
            if (_touchDragOnly) {
                int16_t dx = _touchLastX - _touchStartX;
                int16_t dy = _touchLastY - _touchStartY;
                outEvent.type = (abs(dx) < 36 && abs(dy) < 36)
                                    ? GestureType::TAP
                                    : GestureType::RELEASE;
                return true;
            }
            if (!_swipeFired) {
                int16_t dx = _touchLastX - _touchStartX;
                int16_t dy = _touchLastY - _touchStartY;

                if (abs(dy) >= 48 && abs(dy) > (abs(dx) * 5) / 4) {
                    outEvent.type = (dy < 0) ? GestureType::SWIPE_UP : GestureType::SWIPE_DOWN;
                } else if (abs(dx) >= 60 && abs(dx) > (abs(dy) * 5) / 4) {
                    outEvent.type = (dx < 0) ? GestureType::SWIPE_LEFT : GestureType::SWIPE_RIGHT;
                } else if (abs(dx) < 36 && abs(dy) < 36) {
                    outEvent.type = GestureType::TAP;
                } else {
                    outEvent.type = GestureType::RELEASE;
                }
                return true;
            }
            outEvent.type = GestureType::RELEASE;
            return true;
        }
        return false;
    }

    s_touchIrqFlag = false;
    _lastTouchPoll = now;

    int16_t txs[2] = {0, 0};
    int16_t tys[2] = {0, 0};
    uint8_t touched = _touch.getPoint(txs, tys, 2);

    if (touched > 0) {
        auto clampTouch = [](int16_t &tx, int16_t &ty) {
            if (tx < 0) tx = 0;
            if (tx >= BoardConfig::SCREEN_WIDTH) tx = BoardConfig::SCREEN_WIDTH - 1;
            if (ty < 0) ty = 0;
            if (ty >= BoardConfig::SCREEN_HEIGHT) ty = BoardConfig::SCREEN_HEIGHT - 1;
        };
        clampTouch(txs[0], tys[0]);
        if (touched >= 2) {
            clampTouch(txs[1], tys[1]);
            // CST92xx often reports a ghost 2nd point next to finger 1 during
            // single-finger drags. Treat near-coincident points as one finger so
            // image pan is not stolen by the pinch path.
            const int gdx = abs(static_cast<int>(txs[1]) - static_cast<int>(txs[0]));
            const int gdy = abs(static_cast<int>(tys[1]) - static_cast<int>(tys[0]));
            if ((gdx + gdy) < 48) {
                touched = 1;
            }
        }

        const int16_t tx = txs[0];
        const int16_t ty = tys[0];
        _touchLastMs = now;

        if (_ignoreTouchUntilRelease) {
            _touchActive = true;
            return false;
        }

        if (!_touchActive) {
            if (static_cast<int32_t>(now - _touchCooldownUntilMs) < 0) {
                _touchActive = true;
                _ignoreTouchUntilRelease = true;
                return false;
            }
            _touchActive = true;
            _swipeFired  = false;
            _touchStartX = tx;
            _touchStartY = ty;
            _touchLastX  = tx;
            _touchLastY  = ty;
            _touchDownMs = now;

            outEvent.type    = GestureType::DRAG;
            outEvent.x       = tx;
            outEvent.y       = ty;
            outEvent.startX  = _touchStartX;
            outEvent.startY  = _touchStartY;
            outEvent.fingers = touched >= 2 ? 2 : 1;
            if (outEvent.fingers >= 2) {
                outEvent.x2 = txs[1];
                outEvent.y2 = tys[1];
            }
            return true;
        } else {
            _touchLastX  = tx;
            _touchLastY  = ty;

            outEvent.fingers = touched >= 2 ? 2 : 1;
            if (outEvent.fingers >= 2) {
                outEvent.x2 = txs[1];
                outEvent.y2 = tys[1];
                // Two-finger gestures: never promote to swipe (pinch/pan-zoom owns the stream)
                _swipeFired     = true;
                outEvent.type   = GestureType::DRAG;
                outEvent.x      = tx;
                outEvent.y      = ty;
                outEvent.startX = _touchStartX;
                outEvent.startY = _touchStartY;
                return true;
            }

            // Drag-only (image viewer): keep a continuous DRAG stream — no SWIPE jumps
            if (_touchDragOnly) {
                outEvent.type    = GestureType::DRAG;
                outEvent.x       = tx;
                outEvent.y       = ty;
                outEvent.startX  = _touchStartX;
                outEvent.startY  = _touchStartY;
                outEvent.fingers = 1;
                return true;
            }

            int16_t dx = tx - _touchStartX;
            int16_t dy = ty - _touchStartY;

            if (!_swipeFired && abs(dy) >= 56 && abs(dy) > (abs(dx) * 4) / 3) {
                _swipeFired     = true;
                outEvent.type   = (dy < 0) ? GestureType::SWIPE_UP : GestureType::SWIPE_DOWN;
                outEvent.x      = tx;
                outEvent.y      = ty;
                outEvent.startX = _touchStartX;
                outEvent.startY = _touchStartY;
                outEvent.fingers = 1;
                return true;
            }
            if (!_swipeFired && abs(dx) >= 68 && abs(dx) > (abs(dy) * 4) / 3) {
                _swipeFired     = true;
                outEvent.type   = (dx < 0) ? GestureType::SWIPE_LEFT : GestureType::SWIPE_RIGHT;
                outEvent.x      = tx;
                outEvent.y      = ty;
                outEvent.startX = _touchStartX;
                outEvent.startY = _touchStartY;
                outEvent.fingers = 1;
                return true;
            }

            outEvent.type    = GestureType::DRAG;
            outEvent.x       = tx;
            outEvent.y       = ty;
            outEvent.startX  = _touchStartX;
            outEvent.startY  = _touchStartY;
            outEvent.fingers = 1;
            return true;
        }
    } else if (_touchActive) {
        _touchActive = false;

        if (_ignoreTouchUntilRelease) {
            _ignoreTouchUntilRelease = false;
            _swipeFired = false;
            return false;
        }

        outEvent.x      = _touchLastX;
        outEvent.y      = _touchLastY;
        outEvent.startX = _touchStartX;
        outEvent.startY = _touchStartY;
        outEvent.fingers = 1;

        if (_touchDragOnly) {
            // No swipe promotion — TAP if almost still, else RELEASE (viewer handles edge-exit)
            int16_t dx = _touchLastX - _touchStartX;
            int16_t dy = _touchLastY - _touchStartY;
            if (abs(dx) < 36 && abs(dy) < 36) {
                outEvent.type = GestureType::TAP;
            } else {
                outEvent.type = GestureType::RELEASE;
            }
            return true;
        }

        if (!_swipeFired) {
            int16_t dx = _touchLastX - _touchStartX;
            int16_t dy = _touchLastY - _touchStartY;
            if (abs(dy) >= 48 && abs(dy) > (abs(dx) * 5) / 4) {
                outEvent.type = (dy < 0) ? GestureType::SWIPE_UP : GestureType::SWIPE_DOWN;
            } else if (abs(dx) >= 60 && abs(dx) > (abs(dy) * 5) / 4) {
                outEvent.type = (dx < 0) ? GestureType::SWIPE_LEFT : GestureType::SWIPE_RIGHT;
            } else if (abs(dx) < 36 && abs(dy) < 36) {
                outEvent.type = GestureType::TAP;
            } else {
                outEvent.type = GestureType::RELEASE;
            }
            return true;
        }
        outEvent.type = GestureType::RELEASE;
        return true;
    }

    return false;
}

void HardwareManager::sleepScreen() {
    if (_screenAsleep) {
        return;
    }
    Serial.println("[HW] sleepScreen()");
    if (!_screenHidden) {
        _display.sleep();
        if (_expOk) {
            _exp.digitalWrite(BoardConfig::EXP_DISP_EN, LOW);
        }
    }
    _screenHidden = false;
    _screenAsleep = true;
}

void HardwareManager::wakeScreen(uint8_t targetBrightness) {
    if (!_screenAsleep && !_screenHidden) {
        return;
    }
    Serial.printf("[HW] wakeScreen(bright=%u)\n", targetBrightness);
    if (_expOk) {
        _exp.digitalWrite(BoardConfig::EXP_DISP_EN, HIGH);
        delay(10);
    }
    _display.wakeup();
    _display.setBrightness(targetBrightness);
    _screenAsleep = false;
    _screenHidden = false;
}

void HardwareManager::hideScreen() {
    if (_screenAsleep || _screenHidden) {
        return;
    }
    Serial.println("[HW] hideScreen() panel off, apps keep running");
    _display.sleep();
    if (_expOk) {
        _exp.digitalWrite(BoardConfig::EXP_DISP_EN, LOW);
    }
    _screenHidden = true;
}

void HardwareManager::showScreen(uint8_t targetBrightness) {
    if (!_screenHidden || _screenAsleep) {
        return;
    }
    Serial.printf("[HW] showScreen(bright=%u)\n", targetBrightness);
    if (_expOk) {
        _exp.digitalWrite(BoardConfig::EXP_DISP_EN, HIGH);
        delay(10);
    }
    _display.wakeup();
    _display.setBrightness(targetBrightness);
    _screenHidden = false;
}

WatchTime HardwareManager::getTime() {
    if (_rtcOk) {
        RTC_DateTime dt = _rtc.getDateTime();
        WatchTime wt;
        wt.year    = dt.getYear();
        wt.month   = dt.getMonth();
        wt.day     = dt.getDay();
        wt.hour    = dt.getHour();
        wt.minute  = dt.getMinute();
        wt.second  = dt.getSecond();
        wt.weekday = calcWeekday(wt.year, wt.month, wt.day);
        return wt;
    }

    uint32_t elapsedSec = (millis() - _softBaseMs) / 1000UL;
    WatchTime wt = _softBaseTime;
    uint32_t totalSec = wt.second + elapsedSec;
    wt.second = totalSec % 60;
    uint32_t totalMin = wt.minute + (totalSec / 60);
    wt.minute = totalMin % 60;
    uint32_t totalHr  = wt.hour + (totalMin / 60);
    wt.hour = totalHr % 24;
    uint32_t addDays = totalHr / 24;
    while (addDays > 0) {
        wt.day++;
        if (wt.day > daysInMonth(wt.year, wt.month)) {
            wt.day = 1;
            wt.month++;
            if (wt.month > 12) {
                wt.month = 1;
                wt.year++;
            }
        }
        addDays--;
    }
    wt.weekday = calcWeekday(wt.year, wt.month, wt.day);
    return wt;
}

void HardwareManager::setTime(const WatchTime &t) {
    _softBaseTime = t;
    _softBaseTime.weekday = calcWeekday(t.year, t.month, t.day);
    _softBaseMs = millis();

    if (_rtcOk) {
        RTC_DateTime dt(t.year, t.month, t.day, t.hour, t.minute, t.second);
        _rtc.setDateTime(dt);
        _rtc.hwClockRead();
    }
}

void HardwareManager::applyUtcEpochToRtc(int64_t utcEpoch, int8_t tzOffsetHours) {
    time_t localEpoch = static_cast<time_t>(utcEpoch + static_cast<int64_t>(tzOffsetHours) * 3600LL);
    struct tm tmLocal;
    gmtime_r(&localEpoch, &tmLocal);

    WatchTime wt;
    wt.year    = static_cast<uint16_t>(tmLocal.tm_year + 1900);
    wt.month   = static_cast<uint8_t>(tmLocal.tm_mon + 1);
    wt.day     = static_cast<uint8_t>(tmLocal.tm_mday);
    wt.hour    = static_cast<uint8_t>(tmLocal.tm_hour);
    wt.minute  = static_cast<uint8_t>(tmLocal.tm_min);
    wt.second  = static_cast<uint8_t>(tmLocal.tm_sec);
    wt.weekday = calcWeekday(wt.year, wt.month, wt.day);
    setTime(wt);
    Serial.printf("[RTC] Synced -> %04u-%02u-%02u %02u:%02u:%02u (UTC%+d)\n",
                  wt.year, wt.month, wt.day, wt.hour, wt.minute, wt.second, tzOffsetHours);
}

namespace {

// LiPo open-circuit-ish curve for AXP2101 on T-Watch Ultra (single cell 4.2V).
// Avoids crude linear (mv-3300)/880 which nosedives under SoftAP/Wi‑Fi load sag.
static int lipoMvToPercent(uint16_t mv) {
    static const uint16_t tableMv[]  = {3300, 3400, 3500, 3600, 3700, 3800, 3900, 4000, 4100, 4200};
    static const uint8_t  tablePct[] = {0,    5,    12,   22,   35,   50,   65,   78,   90,   100};
    static const int n = 10;
    if (mv <= tableMv[0]) return 0;
    if (mv >= tableMv[n - 1]) return 100;
    for (int i = 1; i < n; ++i) {
        if (mv <= tableMv[i]) {
            const int mv0 = tableMv[i - 1];
            const int mv1 = tableMv[i];
            const int p0  = tablePct[i - 1];
            const int p1  = tablePct[i];
            return p0 + (p1 - p0) * (static_cast<int>(mv) - mv0) / (mv1 - mv0);
        }
    }
    return 100;
}

} // namespace

void HardwareManager::updateBatteryCache() {
    if (!_pmuOk) {
        return;
    }
    _battCache.battConnected = _pmu.isBatteryConnect();
    _battCache.charging      = _pmu.isCharging();
    _battCache.vbusPresent   = _pmu.isVbusIn();
    _battCache.vbusMv        = _pmu.getVbusVoltage();
    _battCache.sysMv         = _pmu.getSystemVoltage();
    _battCache.dieTempC      = _pmu.getTemperature();

    uint16_t rawMv = _pmu.getBattVoltage();
    // Reject absurd ADC spikes (common right after flash / rail switch).
    if (rawMv < 2800 || rawMv > 4500) {
        if (_battSmoothInit) {
            _battCache.mv = static_cast<uint16_t>(_battMvEma + 0.5f);
            _battCache.percent = _battPctShown >= 0 ? _battPctShown : static_cast<int>(_battPctEma + 0.5f);
        }
        return;
    }

    // EMA on voltage — kills SoftAP TX sag / charge IR bounce.
    constexpr float kMvAlpha = 0.18f;
    if (!_battSmoothInit) {
        _battMvEma = static_cast<float>(rawMv);
        _battSmoothInit = true;
    } else {
        _battMvEma += kMvAlpha * (static_cast<float>(rawMv) - _battMvEma);
    }
    _battCache.mv = static_cast<uint16_t>(_battMvEma + 0.5f);

    int pctVolt = lipoMvToPercent(_battCache.mv);
    // While charging, terminal voltage reads high — nudge curve down slightly
    // so % doesn't jump 80→100 then crash when unplugged.
    if (_battCache.charging && pctVolt > 3) {
        pctVolt -= 3;
        if (pctVolt < 0) pctVolt = 0;
    }

    int pctGauge = _pmu.getBatteryPercent();
    int pctRaw = pctVolt;
    // Blend gauge only when it agrees roughly with voltage (AXP gauge can be wild).
    if (pctGauge >= 0 && pctGauge <= 100) {
        int diff = pctGauge - pctVolt;
        if (diff < 0) diff = -diff;
        if (diff <= 18) {
            pctRaw = (pctVolt * 3 + pctGauge) / 4;
        }
    }

    // Boot: collect a few samples before committing UI % (avoids post-flash jump).
    if (_battBootSamples < 4) {
        ++_battBootSamples;
        if (_battPctEma < 0.0f) {
            _battPctEma = static_cast<float>(pctRaw);
        } else {
            _battPctEma = 0.5f * _battPctEma + 0.5f * static_cast<float>(pctRaw);
        }
        _battPctShown = static_cast<int>(_battPctEma + 0.5f);
        _battCache.percent = _battPctShown;
        return;
    }

    // Slow EMA + one-way rate limit: discharge can't drop >1%/poll, charge >1%/poll.
    constexpr float kPctAlpha = 0.22f;
    if (_battPctEma < 0.0f) {
        _battPctEma = static_cast<float>(pctRaw);
    } else {
        _battPctEma += kPctAlpha * (static_cast<float>(pctRaw) - _battPctEma);
    }
    int target = static_cast<int>(_battPctEma + 0.5f);
    if (target < 0) target = 0;
    if (target > 100) target = 100;

    if (_battPctShown < 0) {
        _battPctShown = target;
    } else if (_battCache.charging || _battCache.vbusPresent) {
        if (target > _battPctShown) {
            _battPctShown += (target - _battPctShown > 1) ? 1 : (target - _battPctShown);
        } else if (target < _battPctShown - 2) {
            // Allow tiny droop while charging only if sustained (noise)
            // but never freefall.
            _battPctShown -= 1;
        }
    } else {
        // Discharging: monotonic-ish — allow +1 recovery from sag, -1 per 2s poll.
        if (target < _battPctShown) {
            _battPctShown -= 1;
        } else if (target > _battPctShown) {
            _battPctShown += 1;
        }
    }
    if (_battPctShown < 0) _battPctShown = 0;
    if (_battPctShown > 100) _battPctShown = 100;
    _battCache.percent = _battPctShown;
}

BatteryInfo HardwareManager::getBatteryInfo() {
    return _battCache;
}
