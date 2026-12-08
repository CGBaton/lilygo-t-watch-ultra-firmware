#pragma once

#include "../hw/HardwareManager.h"
#include "ThemeManager.h"

class BootAnimation {
public:
    static void play(HardwareManager &hw, const ThemeManager &themes);
};
