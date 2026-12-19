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
    Rgb8 primary;   // Main bright accent (pure white in Monochrome B&W)
    Rgb8 secondary; // Slightly softer companion tone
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

    bool hapticsEnabled() const { return _hapticsEnabled; }
    void setHapticsEnabled(bool enabled);

    int8_t utcOffsetHours() const { return _utcOffsetHours; }
    void setUtcOffsetHours(int8_t hrs);

    static constexpr uint8_t PROC_COUNT = 8;
    bool processEnabled(uint8_t idx) const;
    void setProcessEnabled(uint8_t idx, bool on);
    uint8_t processMask() const { return _processMask; }

private:
    void save();

    uint8_t _themeIndex       = 0;     // Default: Monochrome B&W
    uint8_t _brightness       = 220;   // Default bright crisp AMOLED
    uint16_t _sleepTimeoutSec = 30;    // 0 = Never
    bool _hapticsEnabled      = false; // Tap haptics OFF by default to save battery
    int8_t _utcOffsetHours    = 10;    // Default UTC+10 (Vladivostok)
    uint8_t _processMask      = 0xFF;  // bit i = radio/wait process i allowed
};
