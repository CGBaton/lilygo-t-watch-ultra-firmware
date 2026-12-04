#include "BootAnimation.h"
#include "../gfx/CgbBrand.h"

#include <Arduino.h>
#include <math.h>

namespace {

static inline float clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static inline float easeOutCubic(float t) {
    float u = 1.0f - clamp01(t);
    return 1.0f - u * u * u;
}

static inline float easeInOutQuad(float t) {
    t = clamp01(t);
    return (t < 0.5f) ? (2.0f * t * t) : (1.0f - (-2.0f * t + 2.0f) * (-2.0f * t + 2.0f) * 0.5f);
}

// Ultra-fast separable Gaussian optical flash-bloom + cyber scanline burst renderer
static void renderFlashBloom(Canvas &canvas,
                             int cx,
                             int cy,
                             float flashIntensity,
                             float spreadX,
                             float spreadY,
                             Rgb8 accent,
                             bool scanlines) {
    if (flashIntensity <= 0.005f) return;

    const int w = canvas.width();
    const int h = canvas.height();
    uint16_t *fb = canvas.buffer();

    const int maxDy = static_cast<int>(spreadY * 1.45f) + 4;
    int y0 = cy - maxDy;
    int y1 = cy + maxDy;
    if (y0 < 0) y0 = 0;
    if (y1 >= h) y1 = h - 1;

    const int maxDx = static_cast<int>(spreadX * 1.55f) + 4;
    int x0 = cx - maxDx;
    int x1 = cx + maxDx;
    if (x0 < 0) x0 = 0;
    if (x1 >= w) x1 = w - 1;

    const float invSy = 1.0f / (spreadY > 1.0f ? spreadY : 1.0f);
    const float invSx = 1.0f / (spreadX > 1.0f ? spreadX : 1.0f);

    // Precompute 1D horizontal Gaussian weights once per frame (0 expf calls in inner loop!)
    uint8_t colWeight[410];
    for (int x = x0; x <= x1; ++x) {
        float dxNorm = fabsf(static_cast<float>(x - cx)) * invSx;
        float gx = expf(-dxNorm * dxNorm * 1.8f);
        int iw = static_cast<int>(gx * 255.0f + 0.5f);
        colWeight[x] = static_cast<uint8_t>(iw > 255 ? 255 : iw);
    }

    // Precompute 256-entry color ramp from black -> accent -> white-hot core
    uint16_t ramp565[256];
    const Rgb8 white = {255, 255, 255};
    for (int i = 0; i < 256; ++i) {
        float e = i * (1.0f / 255.0f);
        uint8_t whiteMix = static_cast<uint8_t>(clamp01((e - 0.35f) * 1.55f) * 255.0f);
        Rgb8 col = Canvas::lerpRgb(accent, white, whiteMix);
        ramp565[i] = Canvas::rgb(
            static_cast<uint8_t>((col.r * i) >> 8),
            static_cast<uint8_t>((col.g * i) >> 8),
            static_cast<uint8_t>((col.b * i) >> 8)
        );
    }

    for (int y = y0; y <= y1; ++y) {
        float dyNorm = fabsf(static_cast<float>(y - cy)) * invSy;
        float rowEnergy = expf(-dyNorm * dyNorm * 2.4f) * flashIntensity;
        if (rowEnergy < 0.015f) continue;

        if (scanlines && (y & 2)) {
            rowEnergy *= 0.72f;
        }
        int rowScale = static_cast<int>(rowEnergy * 256.0f);
        if (rowScale <= 0) continue;

        uint16_t *rowPtr = fb + y * w;
        for (int x = x0; x <= x1; ++x) {
            int idx = (static_cast<int>(colWeight[x]) * rowScale) >> 8;
            if (idx > 4) {
                if (idx > 255) idx = 255;
                rowPtr[x] = ramp565[idx];
            }
        }
    }
}

} // namespace

void BootAnimation::play(HardwareManager &hw, const ThemeManager &themes) {
    DisplayCO5300 &disp = hw.display();
    Canvas canvas(disp.frameBuffer(), disp.width(), disp.height());
    const ColorTheme &theme = themes.current();
    const uint8_t targetBright = themes.brightness();

    const int cx = disp.width() / 2;
    const int cy = disp.height() / 2 - 8;
    const float targetLogoH = 86.0f; // Wordmark width ~331px (3.852:1) on 410px AMOLED

    // Ensure display is awake and starts cleanly from black
    canvas.clear(0x0000);
    disp.present(false);
    disp.setBrightness(targetBright);

    const uint32_t totalDurationMs = 2650;
    const uint32_t startMs = millis();
    uint32_t frameCount = 0;

    while (true) {
        uint32_t elapsed = millis() - startMs;
        if (elapsed >= totalDurationMs) {
            break;
        }
        frameCount++;

        // Allow skipping splash cleanly with a tap after 700ms
        TouchEvent ev;
        if (hw.pollTouch(ev) && elapsed > 700 &&
            (ev.type == GestureType::TAP || ev.type == GestureType::SWIPE_UP || ev.type == GestureType::SWIPE_DOWN)) {
            break;
        }

        const float tSec = elapsed * 0.001f;
        canvas.clear(0x0000);

        // Phase 1 (0.00 - 0.14s): Crisp central horizontal laser ignition slit
        // Phase 2 (0.14 - 0.42s): Intense white/accent optical flash bloom + scanline burst
        // Phase 3 (0.36 - 1.15s): CGB vector wordmark emerges razor-sharp out of the receding flash
        // Phase 4 (1.15 - 2.25s): Hero hold with subtle specular sheen + pulsing HUD circuit nodes
        // Phase 5 (2.25 - 2.65s): Smooth fade-out into watchface

        // Background HUD circuit traces fade in cleanly after flash peak
        float hudAlpha = clamp01((tSec - 0.55f) / 0.65f);
        if (tSec > 2.25f) {
            hudAlpha *= clamp01((2.65f - tSec) / 0.40f);
        }
        if (hudAlpha > 0.01f) {
            CgbBrand::drawHudBackground(canvas, theme, static_cast<uint8_t>(hudAlpha * 255.0f));
        }

        // Compute optical flash bloom parameters
        float flashIntensity = 0.0f;
        float spreadX = 20.0f;
        float spreadY = 6.0f;
        bool scanlines = true;

        if (tSec < 0.14f) {
            float p = easeOutCubic(tSec / 0.14f);
            flashIntensity = p * 0.95f;
            spreadX = 20.0f + p * 185.0f;
            spreadY = 3.0f + p * 8.0f;
        } else if (tSec < 0.38f) {
            float p = easeOutCubic((tSec - 0.14f) / 0.24f);
            flashIntensity = 0.95f + 0.35f * sinf(p * 3.14159f);
            spreadX = 205.0f + p * 55.0f;
            spreadY = 11.0f + p * 115.0f;
        } else if (tSec < 1.12f) {
            float p = (tSec - 0.38f) / 0.74f;
            float decay = (1.0f - p) * (1.0f - p);
            flashIntensity = 1.15f * decay;
            spreadX = 260.0f - p * 80.0f;
            spreadY = 126.0f - p * 75.0f;
            scanlines = (p < 0.45f);
        }

        // Draw background flash bloom (behind emerging logo once logo becomes solid)
        if (flashIntensity > 0.01f && tSec >= 0.34f) {
            renderFlashBloom(canvas, cx, cy, flashIntensity * 0.75f, spreadX, spreadY, theme.primary, scanlines);
        }

        // Emerging CGB vector wordmark (starts resolving out of the flash at t = 0.30s)
        if (tSec >= 0.30f) {
            float emerge = easeOutCubic(clamp01((tSec - 0.30f) / 0.72f));
            float fadeOut = (tSec > 2.25f) ? clamp01((2.65f - tSec) / 0.40f) : 1.0f;

            // Slight scale zoom-in settle from 1.08 -> 1.00 as it locks in
            float logoH = targetLogoH * (1.08f - 0.08f * emerge);
            // Letter spread pulls cleanly inward as the flash subsides
            float spreadPx = (1.0f - emerge) * 18.0f;

            // Color starts bright white-hot from flash and resolves to exact active theme color
            float hotMix = clamp01(1.0f - (tSec - 0.30f) / 0.52f);
            Rgb8 logoCol = Canvas::lerpRgb(theme.primary, {255, 255, 255}, static_cast<uint8_t>(hotMix * 255.0f));
            uint8_t logoAlpha = static_cast<uint8_t>(clamp01(emerge * 1.25f) * fadeOut * 255.0f);

            CgbBrand::drawCgbLogo(canvas, static_cast<float>(cx), static_cast<float>(cy),
                                  logoH, logoCol, logoAlpha, spreadPx);

            // Subtle crisp cyber subtitle + horizontal accent ticks below logo
            if (tSec > 0.92f) {
                float subA = easeInOutQuad(clamp01((tSec - 0.92f) / 0.38f)) * fadeOut;
                uint8_t subScale = static_cast<uint8_t>(subA * 140.0f);
                uint16_t subCol = Canvas::rgbScaled(theme.primary, subScale);
                uint16_t lineCol = Canvas::rgbScaled(theme.primary, static_cast<uint8_t>(subA * 72.0f));

                int lineY = cy + 78;
                int halfLine = static_cast<int>(108.0f * easeOutCubic(clamp01((tSec - 0.92f) / 0.40f)));
                canvas.drawHLine(cx - halfLine, lineY, halfLine * 2, lineCol);
                canvas.drawTextCentered(cx, lineY + 14, "T-WATCH ULTRA", 2, subCol, 2);
            }
        }

        // Foreground flash flare burst (intense peak right as the letters materialize)
        if (tSec < 0.62f && flashIntensity > 0.02f) {
            float fgFactor = (tSec < 0.34f) ? 1.0f : clamp01((0.62f - tSec) / 0.28f);
            // Crisp horizontal laser core line during ignition & peak
            if (fgFactor > 0.12f) {
                int barW = static_cast<int>(spreadX * 1.85f);
                int barH = (tSec < 0.32f) ? static_cast<int>(2 + fgFactor * 6) : static_cast<int>(1 + fgFactor * 3);
                uint8_t a = static_cast<uint8_t>(clamp01(fgFactor) * 235.0f);
                Rgb8 flareCol = Canvas::lerpRgb(theme.primary, {255, 255, 255}, 210);
                for (int dy = -barH; dy <= barH; ++dy) {
                    uint8_t rowA = static_cast<uint8_t>(a * (1.0f - fabsf(static_cast<float>(dy)) / (barH + 1.0f)));
                    for (int x = cx - barW / 2; x <= cx + barW / 2; ++x) {
                        canvas.addPixel(x, cy + dy, flareCol, rowA);
                    }
                }
            }
            if (tSec < 0.34f) {
                renderFlashBloom(canvas, cx, cy, flashIntensity, spreadX, spreadY, theme.primary, true);
            }
        }

        disp.present(false);
    }

    uint32_t totalElapsed = millis() - startMs;
    float fps = (totalElapsed > 0) ? (frameCount * 1000.0f / totalElapsed) : 0.0f;
    Serial.printf("[BOOT] Splash complete: %u frames in %u ms (%.1f FPS)\n",
                  static_cast<unsigned>(frameCount),
                  static_cast<unsigned>(totalElapsed),
                  fps);

    // Consume any touch that skipped the intro so it cannot bleed into the watchface
    hw.consumeTouchUntilRelease(200);
}
