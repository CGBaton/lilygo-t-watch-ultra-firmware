#pragma once

#include <stdint.h>
#include "../app/ThemeManager.h"

struct PointF {
    float x;
    float y;
};

// High-speed RGB565 software canvas writing byte-swapped pixels for CO5300 QSPI AMOLED
class Canvas {
public:
    Canvas(uint16_t *buffer, uint16_t width, uint16_t height);

    uint16_t width() const  { return _w; }
    uint16_t height() const { return _h; }
    uint16_t *buffer()      { return _buf; }

    // Convert 8-bit RGB to CO5300 wire-order (big-endian) RGB565
    static inline uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
        uint16_t c = (static_cast<uint16_t>(r & 0xF8) << 8) |
                     (static_cast<uint16_t>(g & 0xFC) << 3) |
                     (static_cast<uint16_t>(b) >> 3);
        return static_cast<uint16_t>((c << 8) | (c >> 8));
    }

    static inline uint16_t rgb(Rgb8 c) {
        return rgb(c.r, c.g, c.b);
    }

    static inline Rgb8 scaleRgb(Rgb8 c, uint8_t factor) {
        return {
            static_cast<uint8_t>((static_cast<uint16_t>(c.r) * factor) >> 8),
            static_cast<uint8_t>((static_cast<uint16_t>(c.g) * factor) >> 8),
            static_cast<uint8_t>((static_cast<uint16_t>(c.b) * factor) >> 8)
        };
    }

    static inline uint16_t rgbScaled(Rgb8 c, uint8_t factor) {
        return rgb(scaleRgb(c, factor));
    }

    static inline Rgb8 lerpRgb(Rgb8 a, Rgb8 b, uint8_t t) {
        uint16_t inv = 255 - t;
        return {
            static_cast<uint8_t>((a.r * inv + b.r * t) / 255),
            static_cast<uint8_t>((a.g * inv + b.g * t) / 255),
            static_cast<uint8_t>((a.b * inv + b.b * t) / 255)
        };
    }

    void clear(uint16_t color = 0x0000);
    void setPixel(int x, int y, uint16_t color);
    void blendPixel(int x, int y, Rgb8 src, uint8_t alpha);
    void addPixel(int x, int y, Rgb8 src, uint8_t alpha);

    void drawHLine(int x, int y, int len, uint16_t color);
    void drawVLine(int x, int y, int len, uint16_t color);
    void fillRect(int x, int y, int w, int h, uint16_t color);
    void drawLine(int x0, int y0, int x1, int y1, uint16_t color);
    void drawThickLine(int x0, int y0, int x1, int y1, int thickness, uint16_t color);

    void fillCircle(int cx, int cy, int r, uint16_t color);
    void drawCircle(int cx, int cy, int r, uint16_t color);

    // Arbitrary polygon scanline rasterizer (convex or concave)
    void fillPolygon(const PointF *pts, int count, uint16_t color);
    void fillPolygonBlend(const PointF *pts, int count, Rgb8 color, uint8_t alpha);
    void fillPolygonWithHoleBlend(const PointF *outer, int outerCount,
                                  const PointF *hole, int holeCount,
                                  Rgb8 color, uint8_t alpha);

    // Fast horizontal RGB565 (wire-order) row blit for image viewer
    void blitRgb565Row(int x, int y, const uint16_t *srcPixels, int count);

    // 45-degree chamfered octagonal cyber containers
    void fillChamferRect(int x, int y, int w, int h, int cut, uint16_t color);
    void drawChamferRect(int x, int y, int w, int h, int cut, int thickness, uint16_t color);

    // Crisp geometric uppercase/numeric bitmap UI font
    int measureText(const char *text, int scale, int letterSpacing = 1) const;
    void drawText(int x, int y, const char *text, int scale, uint16_t color, int letterSpacing = 1);
    void drawTextCentered(int cx, int y, const char *text, int scale, uint16_t color, int letterSpacing = 1);
    void drawTextRight(int rightX, int y, const char *text, int scale, uint16_t color, int letterSpacing = 1);

    // Bold 45-degree chamfered octagonal cyber clock numerals (0-9) matching CGB geometry
    void drawCyberDigit(int digit, float x, float y, float w, float h, float stroke, uint16_t color);

    // Subtle chevron arrow (dir: -1 = up, +1 = down, -2 = left, +2 = right)
    void drawChevron(int cx, int cy, int halfW, int height, int dir, int thickness, uint16_t color);

private:
    uint16_t *_buf;
    uint16_t _w;
    uint16_t _h;
};
