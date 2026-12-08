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

// Exact pixel-traced, axis-rectified CGB CAD wordmark polygons (y in [0,1], x in [0,3.852])
static const PointF kPolyC[12] = {
    {0.000f, 0.275f}, {0.260f, 0.000f}, {1.377f, 0.000f}, {1.213f, 0.205f},
    {0.280f, 0.205f}, {0.150f, 0.365f}, {0.150f, 0.655f}, {0.290f, 0.805f},
    {1.246f, 0.805f}, {1.180f, 1.000f}, {0.230f, 1.000f}, {0.000f, 0.755f},
};

static const PointF kPolyG[19] = {
    {1.213f, 0.275f}, {1.459f, 0.000f}, {2.574f, 0.000f}, {2.410f, 0.205f},
    {1.508f, 0.205f}, {1.377f, 0.360f}, {1.377f, 0.665f}, {1.508f, 0.805f},
    {2.377f, 0.805f}, {2.443f, 0.720f}, {2.443f, 0.605f}, {1.770f, 0.605f},
    {1.852f, 0.415f}, {2.475f, 0.415f}, {2.623f, 0.570f}, {2.623f, 0.770f},
    {2.426f, 1.000f}, {1.443f, 1.000f}, {1.213f, 0.755f},
};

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

    // Subtle geometric HUD accent traces inset safely inside the 1.69" rounded corners
    uint8_t traceLvl = static_cast<uint8_t>((30 * static_cast<uint16_t>(intensity)) >> 8);
    uint8_t nodeLvl  = static_cast<uint8_t>((50 * static_cast<uint16_t>(intensity)) >> 8);
    uint8_t dotLvl   = static_cast<uint8_t>((42 * static_cast<uint16_t>(intensity)) >> 8);

    uint16_t cTrace = Canvas::rgbScaled(theme.primary, traceLvl);
    uint16_t cNode  = Canvas::rgbScaled(theme.primary, nodeLvl);
    uint16_t cDot   = Canvas::rgbScaled(theme.primary, dotLvl);

    // Top-right corner chamfer trace (respects ~30px corner radius)
    canvas.drawHLine(w - 92, 34, 52, cTrace);
    canvas.drawLine(w - 40, 34, w - 26, 20, cTrace);
    canvas.fillCircle(w - 92, 34, 1, cNode);
    canvas.fillCircle(w - 64, 34, 1, cDot);

    // Top-left opposing corner tick
    canvas.drawHLine(40, 34, 34, cTrace);
    canvas.drawLine(40, 34, 26, 20, cTrace);
    canvas.fillCircle(74, 34, 1, cDot);

    // Bottom-left & bottom-right 45-deg traces inset cleanly from rounded corners
    canvas.drawVLine(10, h - 68, 28, cTrace);
    canvas.drawLine(10, h - 40, 38, h - 12, cTrace);
    canvas.drawHLine(38, h - 12, 32, cTrace);
    canvas.fillCircle(70, h - 12, 1, cNode);

    canvas.drawVLine(w - 11, h - 68, 28, cTrace);
    canvas.drawLine(w - 11, h - 40, w - 39, h - 12, cTrace);
    canvas.drawHLine(w - 71, h - 12, 32, cTrace);
    canvas.fillCircle(w - 71, h - 12, 1, cNode);

    // Left & right middle edge micro-ticks
    const int dotCount = 5;
    const int dotStep  = 14;
    const int startY   = (h / 2) - ((dotCount - 1) * dotStep) / 2;
    for (int i = 0; i < dotCount; ++i) {
        int dy = startY + i * dotStep;
        uint16_t col = (i == 2) ? cNode : cDot;
        canvas.fillRect(4, dy - 1, 2, 2, col);
        canvas.fillRect(w - 6, dy - 1, 2, 2, col);
    }
}

} // namespace CgbBrand
