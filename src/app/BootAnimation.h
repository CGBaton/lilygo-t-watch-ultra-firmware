#pragma once

#include "../hw/HardwareManager.h"
#include "../gfx/Canvas.h"
#include "ThemeManager.h"

class BootAnimation {
public:
    // Plays the high-FPS flash-reveal CGB splash animation in the active theme color.
    // Smoothly transitions into the watchface at completion (or early tap after 700ms).
    static void play(HardwareManager &hw, const ThemeManager &themes);
};
