#include "CgbBrand.h"

namespace CgbBrand {

namespace {

static void drawNormalizedPoly(Canvas &canvas,
                               const PointF *normPts,
                               int count,
                               float ox,
                               float oy,
                               float scaleH,
                               Rgb8 color,
                               uint8_t alpha) {
    PointF pts[24];
    if (count > 24) count = 24;
    for (int i = 0; i < count; ++i) {
        pts[i].x = ox + normPts[i].x * scaleH;
        pts[i].y = oy + normPts[i].y * scaleH;
    }
    canvas.fillPolygonBlend(pts, count, color, alpha);
}

static void drawNormalizedPolyWithHole(Canvas &canvas,
                                       const PointF *outerNorm,
                                       int outerCount,
                                       const PointF *holeNorm,
                                       int holeCount,
                                       float ox,
                                       float oy,
                                       float scaleH,
                                       Rgb8 color,
                                       uint8_t alpha) {
    PointF outerPts[24];
    PointF holePts[12];
    if (outerCount > 24) outerCount = 24;
    if (holeCount > 12) holeCount = 12;
    for (int i = 0; i < outerCount; ++i) {
        outerPts[i].x = ox + outerNorm[i].x * scaleH;
        outerPts[i].y = oy + outerNorm[i].y * scaleH;
    }
    for (int i = 0; i < holeCount; ++i) {
        holePts[i].x = ox + holeNorm[i].x * scaleH;
        holePts[i].y = oy + holeNorm[i].y * scaleH;
    }
    canvas.fillPolygonWithHoleBlend(outerPts, outerCount, holePts, holeCount, color, alpha);
}

// Exact pixel-traced, axis-rectified unified CGB coordinates
// (y in [0.000, 1.000], x in [0.000, 3.852], zero ad-hoc kerning offsets)

// Letter C (12 vertices, solid outer polygon)
static const PointF kPolyC[12] = {
    {0.000f, 0.275f}, {0.260f, 0.000f}, {1.377f, 0.000f}, {1.213f, 0.205f},
    {0.280f, 0.205f}, {0.150f, 0.365f}, {0.150f, 0.655f}, {0.290f, 0.805f},
    {1.246f, 0.805f}, {1.180f, 1.000f}, {0.230f, 1.000f}, {0.000f, 0.755f},
};

// Letter G (19 vertices, solid outer polygon)
static const PointF kPolyG[19] = {
    {1.213f, 0.275f}, {1.459f, 0.000f}, {2.574f, 0.000f}, {2.410f, 0.205f},
    {1.508f, 0.205f}, {1.377f, 0.360f}, {1.377f, 0.665f}, {1.508f, 0.805f},
    {2.377f, 0.805f}, {2.443f, 0.720f}, {2.443f, 0.605f}, {1.770f, 0.605f},
    {1.852f, 0.415f}, {2.475f, 0.415f}, {2.623f, 0.570f}, {2.623f, 0.770f},
    {2.426f, 1.000f}, {1.443f, 1.000f}, {1.213f, 0.755f},
};

// Letter B outer loop (17 vertices) + inner lower hole (5 vertices)
static const PointF kPolyBOuter[17] = {
    {2.492f, 0.205f}, {2.656f, 0.000f}, {3.607f, 0.000f}, {3.803f, 0.225f},
    {3.803f, 0.375f}, {3.754f, 0.440f}, {3.754f, 0.505f}, {3.852f, 0.590f},
    {3.852f, 0.770f}, {3.672f, 1.000f}, {2.656f, 1.000f}, {2.648f, 0.555f},
    {2.754f, 0.415f}, {3.574f, 0.415f}, {3.639f, 0.345f}, {3.639f, 0.265f},
    {3.574f, 0.205f},
};

static const PointF kPolyBHole[5] = {
    {2.820f, 0.605f}, {3.640f, 0.605f}, {3.688f, 0.705f}, {3.640f, 0.805f},
    {2.820f, 0.805f},
};

} // namespace

void drawCgbLogo(Canvas &canvas,
                 float cx,
                 float cy,
                 float h,
                 Rgb8 color,
                 uint8_t alpha,
                 float letterSpreadPx) {
    if (alpha == 0 || h <= 2.0f) return;

    const float totalW = WORDMARK_ASPECT * h;
    const float baseX  = cx - totalW * 0.5f;
    const float baseY  = cy - h * 0.5f;

    drawNormalizedPoly(canvas, kPolyC, 12, baseX - letterSpreadPx, baseY, h, color, alpha);
    drawNormalizedPoly(canvas, kPolyG, 19, baseX,                  baseY, h, color, alpha);
    drawNormalizedPolyWithHole(canvas, kPolyBOuter, 17, kPolyBHole, 5,
                               baseX + letterSpreadPx, baseY, h, color, alpha);
}

void drawHudBackground(Canvas &canvas,
                       const ColorTheme &theme,
                       uint8_t intensity) {
    if (intensity == 0) return;

    const int w = canvas.width();
    const int h = canvas.height();

    // Dim ~12-16% brightness of active theme accent on pure black OLED
    uint8_t traceLvl = static_cast<uint8_t>((34 * static_cast<uint16_t>(intensity)) >> 8);
    uint8_t nodeLvl  = static_cast<uint8_t>((54 * static_cast<uint16_t>(intensity)) >> 8);
    uint8_t dotLvl   = static_cast<uint8_t>((46 * static_cast<uint16_t>(intensity)) >> 8);

    uint16_t cTrace = Canvas::rgbScaled(theme.primary, traceLvl);
    uint16_t cNode  = Canvas::rgbScaled(theme.primary, nodeLvl);
    uint16_t cDot   = Canvas::rgbScaled(theme.primary, dotLvl);

    // Top-right circuit trace
    canvas.drawLine(w - 14, 10, w - 14, 42, cTrace);
    canvas.drawLine(w - 14, 42, w - 42, 70, cTrace);
    canvas.drawHLine(w - 142, 70, 100, cTrace);
    canvas.drawLine(w - 6, 22, w - 6, 48, cTrace);
    canvas.drawLine(w - 6, 48, w - 34, 76, cTrace);
    canvas.drawHLine(w - 94, 76, 60, cTrace);
    canvas.fillCircle(w - 142, 70, 2, cNode);
    canvas.fillCircle(w - 110, 70, 2, cNode);
    canvas.fillCircle(w - 76,  70, 2, cNode);
    canvas.fillCircle(w - 42,  70, 2, cNode);
    canvas.fillCircle(w - 94,  76, 2, cDot);

    // Subtle top-left opposing corner bracket
    canvas.drawHLine(16, 16, 38, cTrace);
    canvas.drawLine(16, 16, 8, 24, cTrace);
    canvas.drawVLine(8, 24, 34, cTrace);
    canvas.fillCircle(56, 16, 2, cDot);

    // Bottom-left 45-deg angled HUD corner traces
    canvas.drawVLine(10, h - 78, 52, cTrace);
    canvas.drawLine(10, h - 26, 28, h - 8, cTrace);
    canvas.drawHLine(28, h - 8, 72, cTrace);
    canvas.drawLine(18, h - 54, 18, h - 32, cTrace);
    canvas.drawLine(18, h - 32, 34, h - 16, cTrace);
    canvas.drawHLine(34, h - 16, 44, cTrace);
    canvas.fillCircle(102, h - 8, 2, cNode);
    canvas.fillCircle(10, h - 80, 2, cDot);

    // Bottom-right 45-deg angled HUD corner traces
    canvas.drawVLine(w - 11, h - 78, 52, cTrace);
    canvas.drawLine(w - 11, h - 26, w - 29, h - 8, cTrace);
    canvas.drawHLine(w - 101, h - 8, 72, cTrace);
    canvas.drawLine(w - 19, h - 54, w - 19, h - 32, cTrace);
    canvas.drawLine(w - 19, h - 32, w - 35, h - 16, cTrace);
    canvas.drawHLine(w - 79, h - 16, 44, cTrace);
    canvas.fillCircle(w - 103, h - 8, 2, cNode);
    canvas.fillCircle(w - 11, h - 80, 2, cDot);

    // Far-left & far-right middle edges: vertical column of 7 micro-dots
    const int dotCount = 7;
    const int dotStep  = 16;
    const int startY   = (h / 2) - ((dotCount - 1) * dotStep) / 2;
    for (int i = 0; i < dotCount; ++i) {
        int dy = startY + i * dotStep;
        uint16_t col = (i == 3) ? cNode : cDot;
        canvas.fillRect(6, dy - 1, 3, 3, col);
        canvas.fillRect(w - 9, dy - 1, 3, 3, col);
    }
}

} // namespace CgbBrand
