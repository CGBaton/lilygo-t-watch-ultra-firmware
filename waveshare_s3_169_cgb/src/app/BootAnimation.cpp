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
    int y0 = cy - maxDy, y1 = cy + maxDy;
    if (y0 < 0) y0 = 0;
    if (y1 >= h) y1 = h - 1;

    const int maxDx = static_cast<int>(spreadX * 1.55f) + 4;
    int x0 = cx - maxDx, x1 = cx + maxDx;
    if (x0 < 0) x0 = 0;
    if (x1 >= w) x1 = w - 1;

    const float invSy = 1.0f / (spreadY > 1.0f ? spreadY : 1.0f);
    const float invSx = 1.0f / (spreadX > 1.0f ? spreadX : 1.0f);

    uint8_t colWeight[240];
    for (int x = x0; x <= x1; ++x) {
        float dxNorm = fabsf(static_cast<float>(x - cx)) * invSx;
        float gx = expf(-dxNorm * dxNorm * 1.8f);
        int iw = static_cast<int>(gx * 255.0f + 0.5f);
        colWeight[x] = static_cast<uint8_t>(iw > 255 ? 255 : iw);
    }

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
        if (scanlines && (y & 2)) rowEnergy *= 0.72f;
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
    DisplayST7789 &disp = hw.display();
    Canvas canvas(disp.frameBuffer(), disp.width(), disp.height());
    const ColorTheme &theme = themes.current();
    const uint8_t targetBright = themes.brightness();

    const int cx = disp.width() / 2;
    const int cy = disp.height() / 2 - 8;
    const float targetLogoH = 50.0f; // Wordmark width ~193px on 240px display

    canvas.clear(0x0000);
    disp.present(false);
    disp.setBrightness(targetBright);

    const uint32_t totalDurationMs = 2100;
    const uint32_t startMs = millis();
    uint32_t frameCount = 0;

    while (true) {
        uint32_t elapsed = millis() - startMs;
        if (elapsed >= totalDurationMs) break;
        frameCount++;

        TouchEvent ev;
        if (hw.pollTouch(ev) && elapsed > 550 &&
            (ev.type == GestureType::TAP || ev.type == GestureType::SWIPE_UP || ev.type == GestureType::SWIPE_DOWN)) {
            break;
        }

        const float tSec = elapsed * 0.001f;
        canvas.clear(0x0000);

        float hudAlpha = clamp01((tSec - 0.45f) / 0.55f);
        if (tSec > 1.75f) hudAlpha *= clamp01((2.10f - tSec) / 0.35f);
        if (hudAlpha > 0.01f) {
            CgbBrand::drawHudBackground(canvas, theme, static_cast<uint8_t>(hudAlpha * 255.0f));
        }

        float flashIntensity = 0.0f;
        float spreadX = 14.0f;
        float spreadY = 4.0f;
        bool scanlines = true;

        if (tSec < 0.12f) {
            float p = easeOutCubic(tSec / 0.12f);
            flashIntensity = p * 0.90f;
            spreadX = 14.0f + p * 100.0f;
            spreadY = 2.0f + p * 6.0f;
        } else if (tSec < 0.34f) {
            float p = easeOutCubic((tSec - 0.12f) / 0.22f);
            flashIntensity = 0.90f + 0.30f * sinf(p * 3.14159f);
            spreadX = 114.0f + p * 34.0f;
            spreadY = 8.0f + p * 66.0f;
        } else if (tSec < 0.95f) {
            float p = (tSec - 0.34f) / 0.61f;
            float decay = (1.0f - p) * (1.0f - p);
            flashIntensity = 1.05f * decay;
            spreadX = 148.0f - p * 48.0f;
            spreadY = 74.0f - p * 44.0f;
            scanlines = (p < 0.45f);
        }

        if (flashIntensity > 0.01f && tSec >= 0.30f) {
            renderFlashBloom(canvas, cx, cy, flashIntensity * 0.72f, spreadX, spreadY, theme.primary, scanlines);
        }

        if (tSec >= 0.26f) {
            float emerge = easeOutCubic(clamp01((tSec - 0.26f) / 0.62f));
            float fadeOut = (tSec > 1.75f) ? clamp01((2.10f - tSec) / 0.35f) : 1.0f;

            float logoH = targetLogoH * (1.08f - 0.08f * emerge);
            float spreadPx = (1.0f - emerge) * 11.0f;
            float hotMix = clamp01(1.0f - (tSec - 0.26f) / 0.45f);
            Rgb8 logoCol = Canvas::lerpRgb(theme.primary, {255, 255, 255}, static_cast<uint8_t>(hotMix * 255.0f));
            uint8_t logoAlpha = static_cast<uint8_t>(clamp01(emerge * 1.25f) * fadeOut * 255.0f);

            CgbBrand::drawCgbLogo(canvas, static_cast<float>(cx), static_cast<float>(cy),
                                  logoH, logoCol, logoAlpha, spreadPx);

            if (tSec > 0.78f) {
                float subA = easeInOutQuad(clamp01((tSec - 0.78f) / 0.34f)) * fadeOut;
                uint16_t subCol  = Canvas::rgbScaled(theme.primary, static_cast<uint8_t>(subA * 150.0f));
                uint16_t lineCol = Canvas::rgbScaled(theme.primary, static_cast<uint8_t>(subA * 76.0f));
                int lineY = cy + 44;
                int halfLine = static_cast<int>(68.0f * easeOutCubic(clamp01((tSec - 0.78f) / 0.36f)));
                canvas.drawHLine(cx - halfLine, lineY, halfLine * 2, lineCol);
                canvas.drawTextCentered(cx, lineY + 10, "MINI S3", 2, subCol, 2);
            }
        }

        if (tSec < 0.54f && flashIntensity > 0.02f) {
            float fgFactor = (tSec < 0.30f) ? 1.0f : clamp01((0.54f - tSec) / 0.24f);
            if (fgFactor > 0.12f) {
                int barW = static_cast<int>(spreadX * 1.65f);
                int barH = (tSec < 0.28f) ? static_cast<int>(2 + fgFactor * 4) : static_cast<int>(1 + fgFactor * 2);
                uint8_t a = static_cast<uint8_t>(clamp01(fgFactor) * 225.0f);
                Rgb8 flareCol = Canvas::lerpRgb(theme.primary, {255, 255, 255}, 210);
                for (int dy = -barH; dy <= barH; ++dy) {
                    uint8_t rowA = static_cast<uint8_t>(a * (1.0f - fabsf(static_cast<float>(dy)) / (barH + 1.0f)));
                    for (int x = cx - barW / 2; x <= cx + barW / 2; ++x) {
                        canvas.addPixel(x, cy + dy, flareCol, rowA);
                    }
                }
            }
            if (tSec < 0.30f) {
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
    hw.consumeTouchUntilRelease(180);
}
