#include "ThemeManager.h"
#include <Preferences.h>

namespace {

static const ColorTheme kThemes[ThemeManager::THEME_COUNT] = {
    {"MONOCHROME B&W", "MONO B&W", {255, 255, 255}, {190, 190, 190}},
    {"CYBER CYAN",     "CYAN",     {  0, 240, 255}, { 80, 200, 230}},
    {"MATRIX GREEN",   "GREEN",    { 32, 255, 110}, { 60, 210, 120}},
    {"CRIMSON RED",    "RED",      {255,  42,  64}, {220,  80,  96}},
    {"SOLAR AMBER",    "AMBER",    {255, 178,   0}, {235, 155,  50}},
    {"ULTRA VIOLET",   "VIOLET",   {188,  86, 255}, {160, 110, 235}},
    {"ICE BLUE",       "ICE BLUE", { 92, 184, 255}, {120, 190, 245}},
};

static constexpr const char *kPrefsNs = "cgb_mini_cfg";

} // namespace

void ThemeManager::begin() {
    Preferences prefs;
    if (prefs.begin(kPrefsNs, true)) {
        _themeIndex       = prefs.getUChar("theme", 0);
        _brightness       = prefs.getUChar("bright", 210);
        _sleepTimeoutSec  = prefs.getUShort("sleep", 30);
        _timerBeepEnabled = prefs.getBool("tbeep", true);
        _utcOffsetHours   = prefs.getChar("tz_hr", 10);
        prefs.end();
    }
    if (_themeIndex >= THEME_COUNT) _themeIndex = 0;
    if (_brightness < 25) _brightness = 25;
    if (_utcOffsetHours < -12 || _utcOffsetHours > 14) _utcOffsetHours = 10;
}

void ThemeManager::save() {
    Preferences prefs;
    if (prefs.begin(kPrefsNs, false)) {
        prefs.putUChar("theme", _themeIndex);
        prefs.putUChar("bright", _brightness);
        prefs.putUShort("sleep", _sleepTimeoutSec);
        prefs.putBool("tbeep", _timerBeepEnabled);
        prefs.putChar("tz_hr", _utcOffsetHours);
        prefs.end();
    }
}

const ColorTheme &ThemeManager::current() const {
    return kThemes[_themeIndex];
}

const ColorTheme &ThemeManager::themeAt(uint8_t idx) const {
    if (idx >= THEME_COUNT) idx = 0;
    return kThemes[idx];
}

void ThemeManager::setTheme(uint8_t idx) {
    if (idx >= THEME_COUNT) idx = 0;
    if (_themeIndex != idx) {
        _themeIndex = idx;
        save();
    }
}

void ThemeManager::setBrightness(uint8_t val) {
    if (val < 25) val = 25;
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

void ThemeManager::setTimerBeepEnabled(bool enabled) {
    if (_timerBeepEnabled != enabled) {
        _timerBeepEnabled = enabled;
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
