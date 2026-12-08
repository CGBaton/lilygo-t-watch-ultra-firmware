#pragma once

#include "Canvas.h"
#include "../app/ThemeManager.h"

namespace CgbBrand {

static constexpr float WORDMARK_ASPECT = 3.852f;

void drawCgbLogo(Canvas &canvas,
                 float cx,
                 float cy,
                 float heightPx,
                 Rgb8 color,
                 uint8_t alpha = 255,
                 float letterSpreadPx = 0.0f);

// Subtle rounded-corner-aware cyber HUD traces for 240x280 display
void drawHudBackground(Canvas &canvas,
                       const ColorTheme &theme,
                       uint8_t intensity = 255);

} // namespace CgbBrand
