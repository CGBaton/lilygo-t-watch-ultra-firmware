#pragma once

#include "Canvas.h"
#include "../app/ThemeManager.h"

namespace CgbBrand {

// Exact pixel-traced wordmark aspect ratio (width / height = 3.852 : 1)
static constexpr float WORDMARK_ASPECT = 3.852f;

// Draw the clean solid chamfered cyber CGB logo centered at (cx, cy) with letter height `h`.
// Supports alpha blending (0..255) and optional horizontal letter spread for flash-reveal animation.
void drawCgbLogo(Canvas &canvas,
                 float cx,
                 float cy,
                 float h,
                 Rgb8 color,
                 uint8_t alpha = 255,
                 float letterSpreadPx = 0.0f);

// Draw the subtle cyber HUD circuit traces, corner brackets, and edge micro-dots
// matching the background aesthetic of cgb-logo.png (dim ~12-16% of active theme).
void drawHudBackground(Canvas &canvas,
                       const ColorTheme &theme,
                       uint8_t intensity = 255);

} // namespace CgbBrand
