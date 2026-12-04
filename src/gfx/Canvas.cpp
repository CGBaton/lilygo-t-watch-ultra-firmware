#include "Canvas.h"

#include <string.h>
#include <math.h>
#include <algorithm>

namespace {

// Crisp geometric 5x7 ASCII glyph bitmap (32..95, uppercase + digits + symbols)
// Each byte is a column (5 columns per char), bits 0..6 = rows top..bottom
static const uint8_t kFont5x7[][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, // ' ' (32)
    {0x00, 0x00, 0x5F, 0x00, 0x00}, // '!' (33)
    {0x00, 0x07, 0x00, 0x07, 0x00}, // '"' (34)
    {0x14, 0x7F, 0x14, 0x7F, 0x14}, // '#' (35)
    {0x24, 0x2A, 0x7F, 0x2A, 0x12}, // '$' (36)
    {0x23, 0x13, 0x08, 0x64, 0x62}, // '%' (37)
    {0x36, 0x49, 0x55, 0x22, 0x50}, // '&' (38)
    {0x00, 0x05, 0x03, 0x00, 0x00}, // ''' (39)
    {0x00, 0x1C, 0x22, 0x41, 0x00}, // '(' (40)
    {0x00, 0x41, 0x22, 0x1C, 0x00}, // ')' (41)
    {0x14, 0x08, 0x3E, 0x08, 0x14}, // '*' (42)
    {0x08, 0x08, 0x3E, 0x08, 0x08}, // '+' (43)
    {0x00, 0x50, 0x30, 0x00, 0x00}, // ',' (44)
    {0x08, 0x08, 0x08, 0x08, 0x08}, // '-' (45)
    {0x00, 0x60, 0x60, 0x00, 0x00}, // '.' (46)
    {0x20, 0x10, 0x08, 0x04, 0x02}, // '/' (47)
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, // '0' (48)
    {0x00, 0x42, 0x7F, 0x40, 0x00}, // '1' (49)
    {0x62, 0x51, 0x49, 0x49, 0x46}, // '2' (50)
    {0x22, 0x41, 0x49, 0x49, 0x36}, // '3' (51)
    {0x18, 0x14, 0x12, 0x7F, 0x10}, // '4' (52)
    {0x27, 0x45, 0x45, 0x45, 0x39}, // '5' (53)
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, // '6' (54)
    {0x01, 0x71, 0x09, 0x05, 0x03}, // '7' (55)
    {0x36, 0x49, 0x49, 0x49, 0x36}, // '8' (56)
    {0x06, 0x49, 0x49, 0x29, 0x1E}, // '9' (57)
    {0x00, 0x36, 0x36, 0x00, 0x00}, // ':' (58)
    {0x00, 0x56, 0x36, 0x00, 0x00}, // ';' (59)
    {0x08, 0x14, 0x22, 0x41, 0x00}, // '<' (60)
    {0x14, 0x14, 0x14, 0x14, 0x14}, // '=' (61)
    {0x00, 0x41, 0x22, 0x14, 0x08}, // '>' (62)
    {0x02, 0x01, 0x51, 0x09, 0x06}, // '?' (63)
    {0x32, 0x49, 0x79, 0x41, 0x3E}, // '@' (64)
    {0x7C, 0x12, 0x11, 0x12, 0x7C}, // 'A' (65)
    {0x7F, 0x49, 0x49, 0x49, 0x36}, // 'B' (66)
    {0x3E, 0x41, 0x41, 0x41, 0x22}, // 'C' (67)
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, // 'D' (68)
    {0x7F, 0x49, 0x49, 0x49, 0x41}, // 'E' (69)
    {0x7F, 0x09, 0x09, 0x09, 0x01}, // 'F' (70)
    {0x3E, 0x41, 0x49, 0x49, 0x7A}, // 'G' (71)
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, // 'H' (72)
    {0x00, 0x41, 0x7F, 0x41, 0x00}, // 'I' (73)
    {0x20, 0x40, 0x41, 0x3F, 0x01}, // 'J' (74)
    {0x7F, 0x08, 0x14, 0x22, 0x41}, // 'K' (75)
    {0x7F, 0x40, 0x40, 0x40, 0x40}, // 'L' (76)
    {0x7F, 0x02, 0x0C, 0x02, 0x7F}, // 'M' (77)
    {0x7F, 0x04, 0x08, 0x10, 0x7F}, // 'N' (78)
    {0x3E, 0x41, 0x41, 0x41, 0x3E}, // 'O' (79)
    {0x7F, 0x09, 0x09, 0x09, 0x06}, // 'P' (80)
    {0x3E, 0x41, 0x51, 0x21, 0x5E}, // 'Q' (81)
    {0x7F, 0x09, 0x19, 0x29, 0x46}, // 'R' (82)
    {0x26, 0x49, 0x49, 0x49, 0x32}, // 'S' (83)
    {0x01, 0x01, 0x7F, 0x01, 0x01}, // 'T' (84)
    {0x3F, 0x40, 0x40, 0x40, 0x3F}, // 'U' (85)
    {0x1F, 0x20, 0x40, 0x20, 0x1F}, // 'V' (86)
    {0x3F, 0x40, 0x38, 0x40, 0x3F}, // 'W' (87)
    {0x63, 0x14, 0x08, 0x14, 0x63}, // 'X' (88)
    {0x07, 0x08, 0x70, 0x08, 0x07}, // 'Y' (89)
    {0x61, 0x51, 0x49, 0x45, 0x43}, // 'Z' (90)
    {0x00, 0x7F, 0x41, 0x41, 0x00}, // '[' (91)
    {0x02, 0x04, 0x08, 0x10, 0x20}, // '\' (92)
    {0x00, 0x41, 0x41, 0x7F, 0x00}, // ']' (93)
    {0x04, 0x02, 0x01, 0x02, 0x04}, // '^' (94)
    {0x40, 0x40, 0x40, 0x40, 0x40}, // '_' (95)
};

// Crisp 5x7 Russian Cyrillic uppercase glyphs (U+0410 'А' .. U+042F 'Я')
static const uint8_t kCyrillic5x7[32][5] = {
    {0x7C, 0x12, 0x11, 0x12, 0x7C}, // А (0410)
    {0x7F, 0x49, 0x49, 0x49, 0x31}, // Б (0411)
    {0x7F, 0x49, 0x49, 0x49, 0x36}, // В (0412)
    {0x7F, 0x01, 0x01, 0x01, 0x01}, // Г (0413)
    {0x60, 0x3F, 0x21, 0x3F, 0x60}, // Д (0414)
    {0x7F, 0x49, 0x49, 0x49, 0x41}, // Е (0415)
    {0x63, 0x14, 0x7F, 0x14, 0x63}, // Ж (0416)
    {0x22, 0x41, 0x49, 0x49, 0x36}, // З (0417)
    {0x7F, 0x10, 0x08, 0x04, 0x7F}, // И (0418)
    {0x7C, 0x21, 0x12, 0x09, 0x7C}, // Й (0419)
    {0x7F, 0x08, 0x14, 0x22, 0x41}, // К (041A)
    {0x40, 0x3F, 0x01, 0x01, 0x7F}, // Л (041B)
    {0x7F, 0x02, 0x0C, 0x02, 0x7F}, // М (041C)
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, // Н (041D)
    {0x3E, 0x41, 0x41, 0x41, 0x3E}, // О (041E)
    {0x7F, 0x01, 0x01, 0x01, 0x7F}, // П (041F)
    {0x7F, 0x09, 0x09, 0x09, 0x06}, // Р (0420)
    {0x3E, 0x41, 0x41, 0x41, 0x22}, // С (0421)
    {0x01, 0x01, 0x7F, 0x01, 0x01}, // Т (0422)
    {0x47, 0x48, 0x28, 0x18, 0x0F}, // У (0423)
    {0x1C, 0x22, 0x7F, 0x22, 0x1C}, // Ф (0424)
    {0x63, 0x14, 0x08, 0x14, 0x63}, // Х (0425)
    {0x3F, 0x20, 0x20, 0x3F, 0x60}, // Ц (0426)
    {0x07, 0x08, 0x08, 0x08, 0x7F}, // Ч (0427)
    {0x7F, 0x40, 0x7F, 0x40, 0x7F}, // Ш (0428)
    {0x3F, 0x20, 0x3F, 0x20, 0x7F}, // Щ (0429)
    {0x01, 0x7F, 0x48, 0x48, 0x30}, // Ъ (042A)
    {0x7F, 0x48, 0x30, 0x00, 0x7F}, // Ы (042B)
    {0x7F, 0x48, 0x48, 0x48, 0x30}, // Ь (042C)
    {0x22, 0x41, 0x49, 0x49, 0x3E}, // Э (042D)
    {0x7F, 0x08, 0x3E, 0x41, 0x3E}, // Ю (042E)
    {0x46, 0x29, 0x19, 0x09, 0x7F}, // Я (042F)
};

static const uint8_t kGlyphYo[5]     = {0x7C, 0x55, 0x54, 0x55, 0x44}; // Ё (0401)
static const uint8_t kGlyphNumero[5] = {0x7F, 0x0C, 0x7F, 0x25, 0x27}; // № (2116)
static const uint8_t kGlyphTimes[5]  = {0x22, 0x14, 0x08, 0x14, 0x22}; // × (00D7)
static const uint8_t kGlyphDiv[5]    = {0x08, 0x08, 0x2A, 0x08, 0x08}; // ÷ (00F7)
static const uint8_t kGlyphPm[5]     = {0x44, 0x44, 0x5F, 0x44, 0x44}; // ± (00B1)
static const uint8_t kGlyphDeg[5]    = {0x00, 0x06, 0x09, 0x06, 0x00}; // ° (00B0)
static const uint8_t kGlyphPi[5]     = {0x04, 0x7C, 0x04, 0x7C, 0x44}; // π (03C0)
static const uint8_t kGlyphSqrt[5]   = {0x10, 0x20, 0x40, 0x3E, 0x01}; // √ (221A)
static const uint8_t kGlyphDash[5]   = {0x08, 0x08, 0x08, 0x08, 0x08}; // – / —

static uint32_t nextUtf8Codepoint(const char *&p) {
    uint8_t c0 = static_cast<uint8_t>(*p++);
    if (c0 < 0x80) return c0;
    if ((c0 & 0xE0) == 0xC0 && p[0]) {
        uint8_t c1 = static_cast<uint8_t>(*p++);
        return ((c0 & 0x1Fu) << 6) | (c1 & 0x3Fu);
    }
    if ((c0 & 0xF0) == 0xE0 && p[0] && p[1]) {
        uint8_t c1 = static_cast<uint8_t>(*p++);
        uint8_t c2 = static_cast<uint8_t>(*p++);
        return ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
    }
    if ((c0 & 0xF8) == 0xF0 && p[0] && p[1] && p[2]) {
        uint8_t c1 = static_cast<uint8_t>(*p++);
        uint8_t c2 = static_cast<uint8_t>(*p++);
        uint8_t c3 = static_cast<uint8_t>(*p++);
        return ((c0 & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
    }
    return '?';
}

static const uint8_t *lookupGlyph5x7(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') cp = cp - 'a' + 'A';
    if (cp >= 32 && cp <= 95) return kFont5x7[cp - 32];
    if (cp == 123) return kFont5x7['(' - 32];
    if (cp == 125) return kFont5x7[')' - 32];
    if (cp == 124) return kFont5x7['I' - 32];
    if (cp == 126) return kGlyphDash;

    // Russian Cyrillic (normalize lowercase а..я -> А..Я, ё -> Ё)
    if (cp >= 0x0430 && cp <= 0x044F) cp -= 0x20;
    if (cp >= 0x0410 && cp <= 0x042F) return kCyrillic5x7[cp - 0x0410];
    if (cp == 0x0401 || cp == 0x0451) return kGlyphYo;

    switch (cp) {
        case 0x2116: return kGlyphNumero; // №
        case 0x00D7: return kGlyphTimes;  // ×
        case 0x00F7: return kGlyphDiv;    // ÷
        case 0x00B1: return kGlyphPm;     // ±
        case 0x00B0: return kGlyphDeg;    // °
        case 0x03C0:
        case 0x03A0: return kGlyphPi;     // π / Π
        case 0x221A: return kGlyphSqrt;   // √
        case 0x2013:
        case 0x2014: return kGlyphDash;   // – / —
        case 0x00AB: return kFont5x7['<' - 32]; // «
        case 0x00BB: return kFont5x7['>' - 32]; // »
        default:     return kFont5x7[0];  // space
    }
}

static inline void unpackWire565(uint16_t wire, uint8_t &r, uint8_t &g, uint8_t &b) {
    uint16_t c = static_cast<uint16_t>((wire << 8) | (wire >> 8));
    r = static_cast<uint8_t>((c >> 8) & 0xF8);
    g = static_cast<uint8_t>((c >> 3) & 0xFC);
    b = static_cast<uint8_t>((c << 3) & 0xF8);
}

} // namespace

Canvas::Canvas(uint16_t *buffer, uint16_t width, uint16_t height)
    : _buf(buffer), _w(width), _h(height) {}

void Canvas::clear(uint16_t color) {
    if (!_buf) return;
    const size_t total = static_cast<size_t>(_w) * _h;
    if (color == 0x0000) {
        memset(_buf, 0, total * sizeof(uint16_t));
    } else {
        for (size_t i = 0; i < total; ++i) {
            _buf[i] = color;
        }
    }
}

void Canvas::setPixel(int x, int y, uint16_t color) {
    if (x < 0 || y < 0 || x >= _w || y >= _h) return;
    _buf[y * _w + x] = color;
}

void Canvas::blendPixel(int x, int y, Rgb8 src, uint8_t alpha) {
    if (x < 0 || y < 0 || x >= _w || y >= _h || alpha == 0) return;
    if (alpha == 255) {
        _buf[y * _w + x] = rgb(src);
        return;
    }
    uint8_t dr, dg, db;
    unpackWire565(_buf[y * _w + x], dr, dg, db);
    uint16_t inv = 255 - alpha;
    uint8_t r = static_cast<uint8_t>((src.r * alpha + dr * inv) / 255);
    uint8_t g = static_cast<uint8_t>((src.g * alpha + dg * inv) / 255);
    uint8_t b = static_cast<uint8_t>((src.b * alpha + db * inv) / 255);
    _buf[y * _w + x] = rgb(r, g, b);
}

void Canvas::addPixel(int x, int y, Rgb8 src, uint8_t alpha) {
    if (x < 0 || y < 0 || x >= _w || y >= _h || alpha == 0) return;
    uint8_t dr, dg, db;
    unpackWire565(_buf[y * _w + x], dr, dg, db);
    int r = dr + ((src.r * alpha) >> 8);
    int g = dg + ((src.g * alpha) >> 8);
    int b = db + ((src.b * alpha) >> 8);
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    _buf[y * _w + x] = rgb(static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b));
}

void Canvas::drawHLine(int x, int y, int len, uint16_t color) {
    if (y < 0 || y >= _h || len <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int x1 = x + len - 1;
    if (x1 >= _w) x1 = _w - 1;
    if (x0 > x1) return;
    uint16_t *row = _buf + y * _w + x0;
    for (int i = x0; i <= x1; ++i) {
        *row++ = color;
    }
}

void Canvas::drawVLine(int x, int y, int len, uint16_t color) {
    if (x < 0 || x >= _w || len <= 0) return;
    int y0 = y < 0 ? 0 : y;
    int y1 = y + len - 1;
    if (y1 >= _h) y1 = _h - 1;
    if (y0 > y1) return;
    uint16_t *p = _buf + y0 * _w + x;
    for (int j = y0; j <= y1; ++j) {
        *p = color;
        p += _w;
    }
}

void Canvas::fillRect(int x, int y, int w, int h, uint16_t color) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w - 1;
    int y1 = y + h - 1;
    if (x1 >= _w) x1 = _w - 1;
    if (y1 >= _h) y1 = _h - 1;
    if (x0 > x1 || y0 > y1) return;
    int span = x1 - x0 + 1;
    for (int row = y0; row <= y1; ++row) {
        uint16_t *dst = _buf + row * _w + x0;
        for (int i = 0; i < span; ++i) {
            dst[i] = color;
        }
    }
}

void Canvas::drawLine(int x0, int y0, int x1, int y1, uint16_t color) {
    int dx = abs(x1 - x0);
    int sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0);
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        setPixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void Canvas::drawThickLine(int x0, int y0, int x1, int y1, int thickness, uint16_t color) {
    if (thickness <= 1) {
        drawLine(x0, y0, x1, y1, color);
        return;
    }
    int dx = x1 - x0;
    int dy = y1 - y0;
    float len = sqrtf(static_cast<float>(dx * dx + dy * dy));
    if (len < 0.5f) {
        fillCircle(x0, y0, thickness / 2, color);
        return;
    }
    float nx = (-dy / len) * (thickness * 0.5f);
    float ny = (dx / len) * (thickness * 0.5f);
    PointF quad[4] = {
        {x0 + nx, y0 + ny},
        {x1 + nx, y1 + ny},
        {x1 - nx, y1 - ny},
        {x0 - nx, y0 - ny}
    };
    fillPolygon(quad, 4, color);
}

void Canvas::fillCircle(int cx, int cy, int r, uint16_t color) {
    if (r <= 0) {
        setPixel(cx, cy, color);
        return;
    }
    int r2 = r * r;
    for (int dy = -r; dy <= r; ++dy) {
        int y = cy + dy;
        if (y < 0 || y >= _h) continue;
        int dx = static_cast<int>(sqrtf(static_cast<float>(r2 - dy * dy)) + 0.5f);
        drawHLine(cx - dx, y, 2 * dx + 1, color);
    }
}

void Canvas::drawCircle(int cx, int cy, int r, uint16_t color) {
    int x = r;
    int y = 0;
    int err = 1 - x;
    while (x >= y) {
        setPixel(cx + x, cy + y, color);
        setPixel(cx + y, cy + x, color);
        setPixel(cx - y, cy + x, color);
        setPixel(cx - x, cy + y, color);
        setPixel(cx - x, cy - y, color);
        setPixel(cx - y, cy - x, color);
        setPixel(cx + y, cy - x, color);
        setPixel(cx + x, cy - y, color);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x + 1);
        }
    }
}

void Canvas::fillPolygon(const PointF *pts, int count, uint16_t color) {
    if (!pts || count < 3) return;

    float minYf = pts[0].y;
    float maxYf = pts[0].y;
    for (int i = 1; i < count; ++i) {
        if (pts[i].y < minYf) minYf = pts[i].y;
        if (pts[i].y > maxYf) maxYf = pts[i].y;
    }

    int yStart = static_cast<int>(floorf(minYf));
    int yEnd   = static_cast<int>(ceilf(maxYf));
    if (yStart < 0) yStart = 0;
    if (yEnd >= _h) yEnd = _h - 1;
    if (yStart > yEnd) return;

    float nodes[32];
    for (int y = yStart; y <= yEnd; ++y) {
        float scanY = static_cast<float>(y) + 0.5f;
        int nodeCount = 0;
        int j = count - 1;
        for (int i = 0; i < count; ++i) {
            float yi = pts[i].y;
            float yj = pts[j].y;
            if ((yi < scanY && yj >= scanY) || (yj < scanY && yi >= scanY)) {
                if (nodeCount < 32) {
                    nodes[nodeCount++] = pts[i].x + (scanY - yi) / (yj - yi) * (pts[j].x - pts[i].x);
                }
            }
            j = i;
        }

        // Insertion sort small node list
        for (int a = 1; a < nodeCount; ++a) {
            float key = nodes[a];
            int b = a - 1;
            while (b >= 0 && nodes[b] > key) {
                nodes[b + 1] = nodes[b];
                --b;
            }
            nodes[b + 1] = key;
        }

        for (int a = 0; a + 1 < nodeCount; a += 2) {
            int x0 = static_cast<int>(ceilf(nodes[a] - 0.5f));
            int x1 = static_cast<int>(floorf(nodes[a + 1] - 0.5f));
            if (x0 < 0) x0 = 0;
            if (x1 >= _w) x1 = _w - 1;
            if (x0 <= x1) {
                drawHLine(x0, y, x1 - x0 + 1, color);
            }
        }
    }
}

void Canvas::fillPolygonBlend(const PointF *pts, int count, Rgb8 color, uint8_t alpha) {
    if (alpha == 0) return;
    if (alpha == 255) {
        fillPolygon(pts, count, rgb(color));
        return;
    }
    if (!pts || count < 3) return;

    float minYf = pts[0].y;
    float maxYf = pts[0].y;
    for (int i = 1; i < count; ++i) {
        if (pts[i].y < minYf) minYf = pts[i].y;
        if (pts[i].y > maxYf) maxYf = pts[i].y;
    }

    int yStart = static_cast<int>(floorf(minYf));
    int yEnd   = static_cast<int>(ceilf(maxYf));
    if (yStart < 0) yStart = 0;
    if (yEnd >= _h) yEnd = _h - 1;
    if (yStart > yEnd) return;

    float nodes[32];
    for (int y = yStart; y <= yEnd; ++y) {
        float scanY = static_cast<float>(y) + 0.5f;
        int nodeCount = 0;
        int j = count - 1;
        for (int i = 0; i < count; ++i) {
            float yi = pts[i].y;
            float yj = pts[j].y;
            if ((yi < scanY && yj >= scanY) || (yj < scanY && yi >= scanY)) {
                if (nodeCount < 32) {
                    nodes[nodeCount++] = pts[i].x + (scanY - yi) / (yj - yi) * (pts[j].x - pts[i].x);
                }
            }
            j = i;
        }
        for (int a = 1; a < nodeCount; ++a) {
            float key = nodes[a];
            int b = a - 1;
            while (b >= 0 && nodes[b] > key) {
                nodes[b + 1] = nodes[b];
                --b;
            }
            nodes[b + 1] = key;
        }
        for (int a = 0; a + 1 < nodeCount; a += 2) {
            int x0 = static_cast<int>(ceilf(nodes[a] - 0.5f));
            int x1 = static_cast<int>(floorf(nodes[a + 1] - 0.5f));
            if (x0 < 0) x0 = 0;
            if (x1 >= _w) x1 = _w - 1;
            for (int x = x0; x <= x1; ++x) {
                blendPixel(x, y, color, alpha);
            }
        }
    }
}

void Canvas::fillPolygonWithHoleBlend(const PointF *outer, int outerCount,
                                      const PointF *hole, int holeCount,
                                      Rgb8 color, uint8_t alpha) {
    if (alpha == 0 || !outer || outerCount < 3) return;

    float minYf = outer[0].y;
    float maxYf = outer[0].y;
    for (int i = 1; i < outerCount; ++i) {
        if (outer[i].y < minYf) minYf = outer[i].y;
        if (outer[i].y > maxYf) maxYf = outer[i].y;
    }

    int yStart = static_cast<int>(floorf(minYf));
    int yEnd   = static_cast<int>(ceilf(maxYf));
    if (yStart < 0) yStart = 0;
    if (yEnd >= _h) yEnd = _h - 1;
    if (yStart > yEnd) return;

    const uint16_t solidColor = rgb(color);
    float nodes[48];

    auto collectEdges = [&](const PointF *pts, int count, float scanY, int &nodeCount) {
        if (!pts || count < 3) return;
        int j = count - 1;
        for (int i = 0; i < count; ++i) {
            float yi = pts[i].y;
            float yj = pts[j].y;
            if ((yi < scanY && yj >= scanY) || (yj < scanY && yi >= scanY)) {
                if (nodeCount < 48) {
                    nodes[nodeCount++] = pts[i].x + (scanY - yi) / (yj - yi) * (pts[j].x - pts[i].x);
                }
            }
            j = i;
        }
    };

    for (int y = yStart; y <= yEnd; ++y) {
        float scanY = static_cast<float>(y) + 0.5f;
        int nodeCount = 0;
        collectEdges(outer, outerCount, scanY, nodeCount);
        collectEdges(hole, holeCount, scanY, nodeCount);

        for (int a = 1; a < nodeCount; ++a) {
            float key = nodes[a];
            int b = a - 1;
            while (b >= 0 && nodes[b] > key) {
                nodes[b + 1] = nodes[b];
                --b;
            }
            nodes[b + 1] = key;
        }

        for (int a = 0; a + 1 < nodeCount; a += 2) {
            int x0 = static_cast<int>(ceilf(nodes[a] - 0.5f));
            int x1 = static_cast<int>(floorf(nodes[a + 1] - 0.5f));
            if (x0 < 0) x0 = 0;
            if (x1 >= _w) x1 = _w - 1;
            if (x0 > x1) continue;
            if (alpha == 255) {
                drawHLine(x0, y, x1 - x0 + 1, solidColor);
            } else {
                for (int x = x0; x <= x1; ++x) {
                    blendPixel(x, y, color, alpha);
                }
            }
        }
    }
}

void Canvas::blitRgb565Row(int x, int y, const uint16_t *srcPixels, int count) {
    if (!srcPixels || count <= 0 || y < 0 || y >= _h) return;
    int srcOffset = 0;
    if (x < 0) {
        srcOffset = -x;
        count += x;
        x = 0;
    }
    if (x >= _w || count <= 0) return;
    if (x + count > _w) count = _w - x;
    memcpy(_buf + y * _w + x, srcPixels + srcOffset, static_cast<size_t>(count) * sizeof(uint16_t));
}

void Canvas::fillChamferRect(int x, int y, int w, int h, int cut, uint16_t color) {
    if (w <= 0 || h <= 0) return;
    int maxCut = (w < h ? w : h) / 2;
    if (cut > maxCut) cut = maxCut;
    if (cut <= 0) {
        fillRect(x, y, w, h, color);
        return;
    }
    PointF oct[8] = {
        {static_cast<float>(x + cut),     static_cast<float>(y)},
        {static_cast<float>(x + w - cut), static_cast<float>(y)},
        {static_cast<float>(x + w),       static_cast<float>(y + cut)},
        {static_cast<float>(x + w),       static_cast<float>(y + h - cut)},
        {static_cast<float>(x + w - cut), static_cast<float>(y + h)},
        {static_cast<float>(x + cut),     static_cast<float>(y + h)},
        {static_cast<float>(x),           static_cast<float>(y + h - cut)},
        {static_cast<float>(x),           static_cast<float>(y + cut)},
    };
    fillPolygon(oct, 8, color);
}

void Canvas::drawChamferRect(int x, int y, int w, int h, int cut, int thickness, uint16_t color) {
    if (w <= 0 || h <= 0) return;
    int maxCut = (w < h ? w : h) / 2;
    if (cut > maxCut) cut = maxCut;
    if (thickness < 1) thickness = 1;

    int x0 = x, y0 = y, x1 = x + w - 1, y1 = y + h - 1;
    for (int t = 0; t < thickness; ++t) {
        int c = cut > t ? cut - t : 0;
        drawHLine(x0 + c, y0 + t, (x1 - c) - (x0 + c) + 1, color);
        drawHLine(x0 + c, y1 - t, (x1 - c) - (x0 + c) + 1, color);
        drawVLine(x0 + t, y0 + c, (y1 - c) - (y0 + c) + 1, color);
        drawVLine(x1 - t, y0 + c, (y1 - c) - (y0 + c) + 1, color);
        if (c > 0) {
            drawLine(x0 + t, y0 + c, x0 + c, y0 + t, color);
            drawLine(x1 - c, y0 + t, x1 - t, y0 + c, color);
            drawLine(x1 - t, y1 - c, x1 - c, y1 - t, color);
            drawLine(x0 + c, y1 - t, x0 + t, y1 - c, color);
        }
    }
}

int Canvas::measureText(const char *text, int scale, int letterSpacing) const {
    if (!text || !*text) return 0;
    int count = 0;
    const char *p = text;
    while (*p) {
        nextUtf8Codepoint(p);
        ++count;
    }
    if (count == 0) return 0;
    return count * (5 * scale) + (count - 1) * (letterSpacing * scale);
}

void Canvas::drawText(int x, int y, const char *text, int scale, uint16_t color, int letterSpacing) {
    if (!text || scale <= 0) return;
    int curX = x;
    const char *p = text;
    while (*p) {
        uint32_t cp = nextUtf8Codepoint(p);
        const uint8_t *cols = lookupGlyph5x7(cp);
        for (int c = 0; c < 5; ++c) {
            uint8_t bits = cols[c];
            for (int r = 0; r < 7; ++r) {
                if (bits & (1u << r)) {
                    fillRect(curX + c * scale, y + r * scale, scale, scale, color);
                }
            }
        }
        curX += (5 + letterSpacing) * scale;
    }
}

void Canvas::drawTextCentered(int cx, int y, const char *text, int scale, uint16_t color, int letterSpacing) {
    int tw = measureText(text, scale, letterSpacing);
    drawText(cx - tw / 2, y, text, scale, color, letterSpacing);
}

void Canvas::drawTextRight(int rightX, int y, const char *text, int scale, uint16_t color, int letterSpacing) {
    int tw = measureText(text, scale, letterSpacing);
    drawText(rightX - tw, y, text, scale, color, letterSpacing);
}

void Canvas::drawChevron(int cx, int cy, int halfW, int height, int dir, int thickness, uint16_t color) {
    if (dir == -1) { // Up chevron ^
        drawThickLine(cx - halfW, cy + height / 2, cx, cy - height / 2, thickness, color);
        drawThickLine(cx, cy - height / 2, cx + halfW, cy + height / 2, thickness, color);
    } else if (dir == 1) { // Down chevron v
        drawThickLine(cx - halfW, cy - height / 2, cx, cy + height / 2, thickness, color);
        drawThickLine(cx, cy + height / 2, cx + halfW, cy - height / 2, thickness, color);
    } else if (dir == -2) { // Left chevron <
        drawThickLine(cx + height / 2, cy - halfW, cx - height / 2, cy, thickness, color);
        drawThickLine(cx - height / 2, cy, cx + height / 2, cy + halfW, thickness, color);
    } else { // Right chevron >
        drawThickLine(cx - height / 2, cy - halfW, cx + height / 2, cy, thickness, color);
        drawThickLine(cx + height / 2, cy, cx - height / 2, cy + halfW, thickness, color);
    }
}

void Canvas::drawCyberDigit(int digit, float x, float y, float w, float h, float t, uint16_t color) {
    // Solid continuous CAD octagonal numerals (0-9) matching CGB logo geometry:
    // uniform horizontal/vertical stroke thickness `t`, exact 45-deg outer chamfers,
    // and perpendicular-thickness-preserving 45-deg inner miters (zero pointy tips).
    if (digit < 0 || digit > 9) return;

    const float x0  = x;
    const float x1  = x + w;
    const float y0  = y;
    const float y1  = y + h;
    const float ym0 = y + (h - t) * 0.5f;
    const float ym1 = ym0 + t;
    const float ym  = y + h * 0.5f;

    // Outer 45-deg corner chamfer matching CGB ratio (0.26 / 0.23 ≈ 1.12)
    // Inner 45-deg miter inset `ci = co - (2 - sqrt(2)) * t` guarantees diagonal stroke == t
    const float co  = t * 1.12f;
    const float ci  = co - 0.5858f * t;
    const float coM = t * 0.85f;
    const float ciM = coM - 0.5858f * t;

    auto drawHollowOct = [&](float rx0, float ry0, float rx1, float ry1,
                             float cTL, float cTR, float cBL, float cBR) {
        const float xm   = (rx0 + rx1) * 0.5f;
        const float iTL  = (cTL > 0.5858f * t) ? (cTL - 0.5858f * t) : 0.0f;
        const float iTR  = (cTR > 0.5858f * t) ? (cTR - 0.5858f * t) : 0.0f;
        const float iBL  = (cBL > 0.5858f * t) ? (cBL - 0.5858f * t) : 0.0f;
        const float iBR  = (cBR > 0.5858f * t) ? (cBR - 0.5858f * t) : 0.0f;

        // Left half (overlapping centerline by 0.5px for seam-free scanline join)
        PointF left[12] = {
            {xm + 0.5f,        ry0},
            {xm + 0.5f,        ry0 + t},
            {rx0 + t + iTL,    ry0 + t},
            {rx0 + t,          ry0 + t + iTL},
            {rx0 + t,          ry1 - t - iBL},
            {rx0 + t + iBL,    ry1 - t},
            {xm + 0.5f,        ry1 - t},
            {xm + 0.5f,        ry1},
            {rx0 + cBL,        ry1},
            {rx0,              ry1 - cBL},
            {rx0,              ry0 + cTL},
            {rx0 + cTL,        ry0},
        };
        fillPolygon(left, 12, color);

        // Right half (exact horizontal mirror)
        PointF right[12] = {
            {xm - 0.5f,        ry0},
            {rx1 - cTR,        ry0},
            {rx1,              ry0 + cTR},
            {rx1,              ry1 - cBR},
            {rx1 - cBR,        ry1},
            {xm - 0.5f,        ry1},
            {xm - 0.5f,        ry1 - t},
            {rx1 - t - iBR,    ry1 - t},
            {rx1 - t,          ry1 - t - iBR},
            {rx1 - t,          ry0 + t + iTR},
            {rx1 - t - iTR,    ry0 + t},
            {xm - 0.5f,        ry0 + t},
        };
        fillPolygon(right, 12, color);
    };

    switch (digit) {
        case 0: {
            drawHollowOct(x0, y0, x1, y1, co, co, co, co);
            break;
        }
        case 1: {
            const float sx = x0 + (w - t) * 0.56f;
            const float arm = t * 1.05f;
            PointF p[7] = {
                {sx,           y0},
                {sx + t,       y0},
                {sx + t,       y1},
                {sx,           y1},
                {sx,           y0 + t * 1.15f},
                {sx - arm,     y0 + arm + t * 0.90f},
                {sx - arm,     y0 + arm},
            };
            fillPolygon(p, 7, color);
            break;
        }
        case 2: {
            PointF p2[18] = {
                {x0 + t,          y0},
                {x1 - co,         y0},
                {x1,              y0 + co},
                {x1,              ym1 - coM},
                {x1 - coM,        ym1},
                {x0 + t + ciM,    ym1},
                {x0 + t,          ym1 + ciM},
                {x0 + t,          y1 - t},
                {x1,              y1 - t},
                {x1,              y1},
                {x0,              y1},
                {x0,              ym0 + coM},
                {x0 + coM,        ym0},
                {x1 - t - ciM,    ym0},
                {x1 - t,          ym0 - ciM},
                {x1 - t,          y0 + t + ci},
                {x1 - t - ci,     y0 + t},
                {x0,              y0 + t},
            };
            fillPolygon(p2, 18, color);
            break;
        }
        case 3: {
            const float pinch = t * 0.35f;
            const float midLeft = x0 + t * 0.90f;
            PointF p[21] = {
                {x0 + t,          y0},
                {x1 - co,         y0},
                {x1,              y0 + co},
                {x1,              ym - pinch},
                {x1 - pinch,      ym},
                {x1,              ym + pinch},
                {x1,              y1 - co},
                {x1 - co,         y1},
                {x0 + t,          y1},
                {x0,              y1 - t},
                {x1 - t - ci,     y1 - t},
                {x1 - t,          y1 - t - ci},
                {x1 - t,          ym1 + ciM},
                {x1 - t - ciM,    ym1},
                {midLeft - t,     ym1},
                {midLeft,         ym0},
                {x1 - t - ciM,    ym0},
                {x1 - t,          ym0 - ciM},
                {x1 - t,          y0 + t + ci},
                {x1 - t - ci,     y0 + t},
                {x0,              y0 + t},
            };
            fillPolygon(p, 21, color);
            break;
        }
        case 4: {
            PointF p[12] = {
                {x0,              y0},
                {x0 + t,          y0},
                {x0 + t,          ym0 - ciM},
                {x0 + t + ciM,    ym0},
                {x1 - t,          ym0},
                {x1 - t,          y0},
                {x1,              y0},
                {x1,              y1},
                {x1 - t,          y1},
                {x1 - t,          ym1},
                {x0 + coM,        ym1},
                {x0,              ym1 - coM},
            };
            fillPolygon(p, 12, color);
            break;
        }
        case 5: {
            PointF p[18] = {
                {x0,              y0},
                {x1,              y0},
                {x1,              y0 + t},
                {x0 + t,          y0 + t},
                {x0 + t,          ym0 - ciM},
                {x0 + t + ciM,    ym0},
                {x1 - coM,        ym0},
                {x1,              ym0 + coM},
                {x1,              y1 - co},
                {x1 - co,         y1},
                {x0 + t,          y1},
                {x0,              y1 - t},
                {x1 - t - ci,     y1 - t},
                {x1 - t,          y1 - t - ci},
                {x1 - t,          ym1 + ciM},
                {x1 - t - ciM,    ym1},
                {x0 + coM,        ym1},
                {x0,              ym1 - coM},
            };
            fillPolygon(p, 18, color);
            break;
        }
        case 6: {
            drawHollowOct(x0, ym0, x1, y1, 0.0f, coM, co, co);
            PointF topSpine[8] = {
                {x0,              ym0 + 0.5f},
                {x0,              y0 + co},
                {x0 + co,         y0},
                {x1,              y0},
                {x1 - t,          y0 + t},
                {x0 + t + ci,     y0 + t},
                {x0 + t,          y0 + t + ci},
                {x0 + t,          ym0 + 0.5f},
            };
            fillPolygon(topSpine, 8, color);
            break;
        }
        case 7: {
            PointF p[8] = {
                {x0 + t,          y0},
                {x1 - co,         y0},
                {x1,              y0 + co},
                {x1,              y1},
                {x1 - t,          y1},
                {x1 - t,          y0 + t + ci},
                {x1 - t - ci,     y0 + t},
                {x0,              y0 + t},
            };
            fillPolygon(p, 8, color);
            break;
        }
        case 8: {
            drawHollowOct(x0, y0,  x1, ym1, co,  co,  coM, coM);
            drawHollowOct(x0, ym0, x1, y1,  coM, coM, co,  co);
            break;
        }
        case 9: {
            drawHollowOct(x0, y0, x1, ym1, co, co, coM, 0.0f);
            PointF botSpine[8] = {
                {x1,              ym1 - 0.5f},
                {x1,              y1 - co},
                {x1 - co,         y1},
                {x0 + t,          y1},
                {x0,              y1 - t},
                {x1 - t - ci,     y1 - t},
                {x1 - t,          y1 - t - ci},
                {x1 - t,          ym1 - 0.5f},
            };
            fillPolygon(botSpine, 8, color);
            break;
        }
    }
}
