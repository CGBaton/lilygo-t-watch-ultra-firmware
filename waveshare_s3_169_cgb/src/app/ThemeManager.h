#pragma once

#include <stdint.h>

struct Rgb8 {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

struct ColorTheme {
    const char *name;
    const char *shortName;
    Rgb8 primary;
    Rgb8 secondary;
};

class ThemeManager {
public:
    static constexpr uint8_t THEME_COUNT = 7;

    void begin();

    uint8_t themeIndex() const { return _themeIndex; }
    const ColorTheme &current() const;
    const ColorTheme &themeAt(uint8_t idx) const;
    void setTheme(uint8_t idx);

    uint8_t brightness() const { return _brightness; }
    void setBrightness(uint8_t val);

    uint16_t sleepTimeoutSec() const { return _sleepTimeoutSec; }
    void setSleepTimeoutSec(uint16_t sec);

    // Optional short buzzer alert ONLY when countdown timer finishes (UI taps are always silent)
    bool timerBeepEnabled() const { return _timerBeepEnabled; }
    void setTimerBeepEnabled(bool enabled);

    int8_t utcOffsetHours() const { return _utcOffsetHours; }
    void setUtcOffsetHours(int8_t hrs);

private:
    void save();

    uint8_t  _themeIndex       = 0;    // Default: Monochrome B&W
    uint8_t  _brightness       = 210;  // Crisp readable backlight
    uint16_t _sleepTimeoutSec  = 30;   // 0 = Never
    bool     _timerBeepEnabled = true; // Only for countdown timer finish (UI taps always silent)
    int8_t   _utcOffsetHours   = 10;   // Default UTC+10 (Vladivostok)
};
