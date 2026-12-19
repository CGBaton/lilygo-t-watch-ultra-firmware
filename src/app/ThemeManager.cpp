#include "ThemeManager.h"
#include <Preferences.h>

namespace {

static const ColorTheme kThemes[ThemeManager::THEME_COUNT] = {
    // 0: Default Monochrome Black & White
    {"MONOCHROME B&W", "MONO B&W", {255, 255, 255}, {190, 190, 190}},
    // 1: Cyber Cyan
    {"CYBER CYAN",     "CYAN",     {  0, 240, 255}, { 80, 200, 230}},
    // 2: Matrix Green
    {"MATRIX GREEN",   "GREEN",    { 32, 255, 110}, { 60, 210, 120}},
    // 3: Crimson Red
    {"CRIMSON RED",    "RED",      {255,  42,  64}, {220,  80,  96}},
    // 4: Solar Amber
    {"SOLAR AMBER",    "AMBER",    {255, 178,   0}, {235, 155,  50}},
    // 5: Ultra Violet
    {"ULTRA VIOLET",   "VIOLET",   {188,  86, 255}, {160, 110, 235}},
    // 6: Ice Blue
    {"ICE BLUE",       "ICE BLUE", { 92, 184, 255}, {120, 190, 245}},
};

static constexpr const char *kPrefsNs = "cgb_cfg";
static constexpr uint8_t kCfgSchemaVer = 2; // v2: migrate tap haptics OFF by default

} // namespace

void ThemeManager::begin() {
    bool needsMigrationSave = false;
    Preferences prefs;
    if (prefs.begin(kPrefsNs, true)) {
        uint8_t ver      = prefs.getUChar("cfg_ver", 0);
        _themeIndex      = prefs.getUChar("theme", 0);
        _brightness      = prefs.getUChar("bright", 220);
        _sleepTimeoutSec = prefs.getUShort("sleep", 30);
        _utcOffsetHours  = prefs.getChar("tz_hr", 10);
        // Radio/wait mask (BLE, Wi-Fi, SoftAP, ESP-NOW, LoRa, RADIO, GPS, IMU).
        // Ignore the old app-tile "procs" key so CALC/NOTES bits are not reused.
        _processMask     = prefs.getUChar("radios", 0xFF);
        if (ver < kCfgSchemaVer) {
            _hapticsEnabled = false; // Override any old saved true -> OFF
            needsMigrationSave = true;
        } else {
            _hapticsEnabled = prefs.getBool("haptic", false);
        }
        prefs.end();
    }
    if (_themeIndex >= THEME_COUNT) {
        _themeIndex = 0;
    }
    if (_brightness < 30) {
        _brightness = 30;
    }
    if (_utcOffsetHours < -12 || _utcOffsetHours > 14) {
        _utcOffsetHours = 10;
    }
    if (needsMigrationSave) {
        save();
    }
}

void ThemeManager::save() {
    Preferences prefs;
    if (prefs.begin(kPrefsNs, false)) {
        prefs.putUChar("cfg_ver", kCfgSchemaVer);
        prefs.putUChar("theme", _themeIndex);
        prefs.putUChar("bright", _brightness);
        prefs.putUShort("sleep", _sleepTimeoutSec);
        prefs.putBool("haptic", _hapticsEnabled);
        prefs.putChar("tz_hr", _utcOffsetHours);
        prefs.putUChar("radios", _processMask);
        prefs.end();
    }
}

const ColorTheme &ThemeManager::current() const {
    return kThemes[_themeIndex];
}

const ColorTheme &ThemeManager::themeAt(uint8_t idx) const {
    if (idx >= THEME_COUNT) {
        idx = 0;
    }
    return kThemes[idx];
}

void ThemeManager::setTheme(uint8_t idx) {
    if (idx >= THEME_COUNT) {
        idx = 0;
    }
    if (_themeIndex != idx) {
        _themeIndex = idx;
        save();
    }
}

void ThemeManager::setBrightness(uint8_t val) {
    if (val < 30) val = 30;
    if (_brightness != val) {
        _brightness = val;
        save();
    }
}

void ThemeManager::setSleepTimeoutSec(uint16_t sec) {
    if (_sleepTimeoutSec != sec) {
        _sleepTimeoutSec = sec;
        save();
    }
}

void ThemeManager::setHapticsEnabled(bool enabled) {
    if (_hapticsEnabled != enabled) {
        _hapticsEnabled = enabled;
        save();
    }
}

bool ThemeManager::processEnabled(uint8_t idx) const {
    if (idx >= PROC_COUNT) return true;
    return (_processMask & static_cast<uint8_t>(1u << idx)) != 0;
}

void ThemeManager::setProcessEnabled(uint8_t idx, bool on) {
    if (idx >= PROC_COUNT) return;
    uint8_t bit = static_cast<uint8_t>(1u << idx);
    uint8_t next = on ? static_cast<uint8_t>(_processMask | bit)
                      : static_cast<uint8_t>(_processMask & static_cast<uint8_t>(~bit));
    if (next != _processMask) {
        _processMask = next;
        save();
    }
}

void ThemeManager::setUtcOffsetHours(int8_t hrs) {
    if (hrs < -12) hrs = -12;
    if (hrs > 14) hrs = 14;
    if (_utcOffsetHours != hrs) {
        _utcOffsetHours = hrs;
        save();
    }
}
