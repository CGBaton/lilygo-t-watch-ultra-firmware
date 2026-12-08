#include "CgbHtmlControl.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

namespace {

// newlib may lack strcasestr; keep a tiny local copy
static const char *cgbStrCaseStr(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return hay;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower(static_cast<unsigned char>(p[i])) ==
               tolower(static_cast<unsigned char>(needle[i]))) {
            ++i;
        }
        if (i == nlen) return p;
    }
    return nullptr;
}

static constexpr int kContentX    = 14;
static constexpr int kContentW    = 382;
static constexpr int kHalfW       = 186;
static constexpr int kHalfGap     = 10;
static constexpr int kRowGap      = 4;
static constexpr int kViewportTop = 74;
static constexpr int kViewportBot = 438;
static constexpr int kViewportH   = kViewportBot - kViewportTop;
// Extra scroll room so last widgets can move above the footer tap zone
static constexpr int kScrollPadBottom = 160;
static constexpr uint32_t kSliderThrottleMs = 80;

// Match render() chrome geometry (fat-finger padding around drawn buttons)
static constexpr int kEscX = 10,  kEscY = 10,  kEscW = 86,  kEscH = 52;
static constexpr int kReloadX = 292, kReloadY = 10, kReloadW = 110, kReloadH = 52;
static constexpr int kUpX = 14,   kUpY = 440, kUpW = 128, kUpH = 52;
static constexpr int kDownX = 268, kDownY = 440, kDownW = 128, kDownH = 52;
static constexpr int kPageX = 148, kPageY = 440, kPageW = 114, kPageH = 52;

static bool hitRect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < (x + w) && py >= y && py < (y + h);
}

static bool hitCircle(int px, int py, int x, int y, int w, int h) {
    if (!hitRect(px, py, x, y, w, h)) return false;
    int cx = x + w / 2;
    int cy = y + h / 2;
    int r  = ((w < h) ? w : h) / 2 - 8;
    int hitR = r + 14;
    int dx = px - cx;
    int dy = py - cy;
    return (dx * dx + dy * dy) <= (hitR * hitR);
}

static Rgb8 rgb565ToRgb8(uint16_t c565) {
    uint8_t r5 = static_cast<uint8_t>((c565 >> 11) & 0x1F);
    uint8_t g6 = static_cast<uint8_t>((c565 >> 5) & 0x3F);
    uint8_t b5 = static_cast<uint8_t>(c565 & 0x1F);
    return {
        static_cast<uint8_t>((r5 << 3) | (r5 >> 2)),
        static_cast<uint8_t>((g6 << 2) | (g6 >> 4)),
        static_cast<uint8_t>((b5 << 3) | (b5 >> 2))
    };
}

static uint16_t contrastTextColor(Rgb8 bg) {
    int luma = (static_cast<int>(bg.r) * 77 +
                static_cast<int>(bg.g) * 150 +
                static_cast<int>(bg.b) * 29) >> 8;
    return (luma > 165) ? 0x0000 : 0xFFFF;
}

static size_t utf8CharLen(uint8_t lead) {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

static void truncUtf8(char *dst, size_t dstCap, const char *src, int maxCodepoints) {
    if (!dst || dstCap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t bi = 0;
    int cps = 0;
    const char *p = src;
    while (*p && cps < maxCodepoints) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
        if (bi + cl >= dstCap) break;
        memcpy(dst + bi, p, cl);
        bi += cl;
        p += cl;
        ++cps;
    }
    dst[bi] = '\0';
}

static const char *kKbRows[3][3] = {
    {"qwertyuiop", "asdfghjkl",  "zxcvbnm._-"},
    {"QWERTYUIOP", "ASDFGHJKL",  "ZXCVBNM!?/"},
    {"1234567890", "@#$%&*+-=",  ":;()[]<>.,"}
};

static bool ieq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower(static_cast<unsigned char>(*a)) != tolower(static_cast<unsigned char>(*b))) return false;
        ++a; ++b;
    }
    return *a == *b;
}

} // namespace

void CgbHtmlControl::copyTrunc(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t n = 0;
    while (src[n] && n + 1 < cap) {
        dst[n] = src[n];
        ++n;
    }
    dst[n] = '\0';
}

uint16_t CgbHtmlControl::parseHexColor(const char *s) {
    if (!s || s[0] != '#') return 0;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    int r = 0, g = 0, b = 0;
    size_t n = strlen(s + 1);
    if (n == 3) {
        int rh = hex(s[1]), gh = hex(s[2]), bh = hex(s[3]);
        if (rh < 0 || gh < 0 || bh < 0) return 0;
        r = (rh << 4) | rh;
        g = (gh << 4) | gh;
        b = (bh << 4) | bh;
    } else if (n == 4) {
        // Raw RGB565 nibble form: #001F / #F800
        int v0 = hex(s[1]), v1 = hex(s[2]), v2 = hex(s[3]), v3 = hex(s[4]);
        if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) return 0;
        return static_cast<uint16_t>((v0 << 12) | (v1 << 8) | (v2 << 4) | v3);
    } else if (n >= 6) {
        int r1 = hex(s[1]), r0 = hex(s[2]);
        int g1 = hex(s[3]), g0 = hex(s[4]);
        int b1 = hex(s[5]), b0 = hex(s[6]);
        if (r1 < 0 || r0 < 0 || g1 < 0 || g0 < 0 || b1 < 0 || b0 < 0) return 0;
        r = (r1 << 4) | r0;
        g = (g1 << 4) | g0;
        b = (b1 << 4) | b0;
    } else {
        return 0;
    }
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

bool CgbHtmlControl::classHas(const char *cls, const char *token) {
    if (!cls || !token) return false;
    const char *p = cls;
    size_t tlen = strlen(token);
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (strncmp(p, token, tlen) == 0) {
            char end = p[tlen];
            if (end == '\0' || end == ' ' || end == '\t' || end == '"' || end == '\'') return true;
        }
        while (*p && *p != ' ' && *p != '\t') ++p;
    }
    return false;
}

bool CgbHtmlControl::attrEq(const char *tag, size_t tagLen, const char *name, char *out, size_t outCap) {
    if (!tag || !name || !out || outCap == 0) return false;
    out[0] = '\0';
    size_t nlen = strlen(name);
    for (size_t i = 0; i + nlen < tagLen; ++i) {
        if ((i == 0 || isspace(static_cast<unsigned char>(tag[i - 1])) || tag[i - 1] == '<') &&
            strncasecmp(tag + i, name, nlen) == 0) {
            size_t j = i + nlen;
            while (j < tagLen && isspace(static_cast<unsigned char>(tag[j]))) ++j;
            if (j >= tagLen || tag[j] != '=') continue;
            ++j;
            while (j < tagLen && isspace(static_cast<unsigned char>(tag[j]))) ++j;
            if (j >= tagLen) return false;
            char quote = 0;
            if (tag[j] == '"' || tag[j] == '\'') {
                quote = tag[j++];
            }
            size_t o = 0;
            while (j < tagLen && o + 1 < outCap) {
                if (quote) {
                    if (tag[j] == quote) break;
                } else {
                    if (isspace(static_cast<unsigned char>(tag[j])) || tag[j] == '>' || tag[j] == '/') break;
                }
                out[o++] = tag[j++];
            }
            out[o] = '\0';
            return o > 0 || quote != 0;
        }
    }
    return false;
}

const char *CgbHtmlControl::findTag(const char *p, const char *end, const char *name, size_t *tagLen) {
    size_t nlen = strlen(name);
    while (p && p < end) {
        const char *lt = static_cast<const char *>(memchr(p, '<', static_cast<size_t>(end - p)));
        if (!lt) return nullptr;
        if (lt + 1 + nlen <= end &&
            strncasecmp(lt + 1, name, nlen) == 0 &&
            (lt[1 + nlen] == '>' || isspace(static_cast<unsigned char>(lt[1 + nlen])) || lt[1 + nlen] == '/')) {
            const char *gt = static_cast<const char *>(memchr(lt, '>', static_cast<size_t>(end - lt)));
            if (!gt) return nullptr;
            if (tagLen) *tagLen = static_cast<size_t>(gt - lt + 1);
            return lt;
        }
        p = lt + 1;
    }
    return nullptr;
}

const char *CgbHtmlControl::tagEnd(const char *tag, size_t tagLen) {
    return tag ? (tag + tagLen) : nullptr;
}

void CgbHtmlControl::stripTagsToText(const char *src, char *dst, size_t dstCap) {
    if (!dst || dstCap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t n = 0;
    bool inTag = false;
    for (const char *p = src; *p && n + 1 < dstCap; ++p) {
        char ch = *p;
        if (ch == '<') { inTag = true; continue; }
        if (ch == '>') { inTag = false; continue; }
        if (inTag) continue;
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
        // collapse spaces
        if (ch == ' ' && (n == 0 || dst[n - 1] == ' ')) continue;
        dst[n++] = ch;
    }
    while (n > 0 && isspace(static_cast<unsigned char>(dst[n - 1]))) --n;
    dst[n] = '\0';
}

void CgbHtmlControl::innerText(const char *openEnd, const char *closeName, char *out, size_t outCap) {
    out[0] = '\0';
    if (!openEnd || !closeName) return;
    char closePat[24];
    snprintf(closePat, sizeof(closePat), "</%s", closeName);
    const char *close = cgbStrCaseStr(openEnd, closePat);
    if (!close) {
        // Self-closing / truncated — take a short plain run
        stripTagsToText(openEnd, out, outCap);
        return;
    }
    size_t rawLen = static_cast<size_t>(close - openEnd);
    char raw[96];
    size_t copyN = (rawLen < sizeof(raw) - 1) ? rawLen : (sizeof(raw) - 1);
    memcpy(raw, openEnd, copyN);
    raw[copyN] = '\0';
    stripTagsToText(raw, out, outCap);
}

bool CgbHtmlControl::looksLikeCgbControl(const char *html, size_t len, bool looseDetect) {
    if (!html || len < 8) return false;
    // Explicit markers preferred
    if (cgbStrCaseStr(html, "cgb-ui") || cgbStrCaseStr(html, "data-cgb") ||
        cgbStrCaseStr(html, "name=\"cgb-control\"") || cgbStrCaseStr(html, "name='cgb-control'") ||
        cgbStrCaseStr(html, "cgb-control")) {
        return true;
    }
    bool hasData = (cgbStrCaseStr(html, "data-id") != nullptr) ||
                   (cgbStrCaseStr(html, "data-action") != nullptr);
    bool hasCtrl = (cgbStrCaseStr(html, "<button") != nullptr) ||
                   (cgbStrCaseStr(html, "type=\"checkbox\"") != nullptr) ||
                   (cgbStrCaseStr(html, "type='checkbox'") != nullptr) ||
                   (cgbStrCaseStr(html, "type=\"range\"") != nullptr) ||
                   (cgbStrCaseStr(html, "type='range'") != nullptr) ||
                   (cgbStrCaseStr(html, "class=\"value\"") != nullptr) ||
                   (cgbStrCaseStr(html, "class='value'") != nullptr) ||
                   (cgbStrCaseStr(html, "<form") != nullptr);
    // Strict path (home routers): require dialect attrs so captive portals don't hijack UI
    if (hasData) return true;
    // SoftAP / CGB devices: any control-looking HTML is enough
    if (looseDetect && hasCtrl) return true;
    return false;
}

void CgbHtmlControl::reset() {
    _active = false;
    _kbOpen = false;
    _dirty = true;
    _title[0] = '\0';
    _formAction[0] = '\0';
    copyTrunc(_formMethod, sizeof(_formMethod), "POST");
    _widgetCount = 0;
    _contentHeight = 0;
    _scrollY = 0;
    _dragSliderIdx = -1;
    _heldBtnIdx = -1;
    _pressIdx = -1;
    _chromePress = Chrome::NONE;
    _pressConsumed = false;
    _inputIdx = -1;
    _draft[0] = '\0';
    _draftLen = 0;
    _dragScrollLastY = -1;
    _toast[0] = '\0';
    _toastUntilMs = 0;
    _skippedTags = 0;
    _htmlBytes = 0;
    _hitWidgetCap = false;
    // Keep lastError across reset only when explicitly cleared by callers
}

void CgbHtmlControl::close() {
    reset();
}

void CgbHtmlControl::addWidget(WidgetType type, const char *idStr, const char *label,
                               const char *action, const char *method,
                               int16_t minV, int16_t maxV, int16_t step, int16_t value,
                               const char *text, uint8_t flags, uint16_t color565) {
    if (_widgetCount >= MAX_WIDGETS) {
        _hitWidgetCap = true;
        ++_skippedTags;
        Serial.printf("[HTML] SKIP widget CAP type=%u label='%s'\n",
                      static_cast<unsigned>(type), label ? label : "");
        return;
    }
    Widget &w = _widgets[_widgetCount];
    memset(&w, 0, sizeof(w));
    w.id = static_cast<uint8_t>(_widgetCount);
    // Prefer numeric data-id when present
    if (idStr && idStr[0]) {
        int parsed = atoi(idStr);
        if (parsed >= 0 && parsed <= 255 && (parsed > 0 || idStr[0] == '0')) {
            w.id = static_cast<uint8_t>(parsed);
        }
    }
    w.type   = type;
    w.flags  = flags;
    w.minVal = minV;
    w.maxVal = (maxV >= minV) ? maxV : minV;
    w.step   = (step > 0) ? step : 1;
    w.value  = value;
    if ((flags & F_COLOR) && color565 != 0) {
        w.minVal = static_cast<int16_t>(color565); // RGB565 stored in minVal like EspApp
    }
    copyTrunc(w.label, sizeof(w.label), label && label[0] ? label : (idStr && idStr[0] ? idStr : "CTRL"));
    copyTrunc(w.text, sizeof(w.text), text ? text : "");
    if (action && action[0]) copyTrunc(w.action, sizeof(w.action), action);
    else if (_formAction[0]) copyTrunc(w.action, sizeof(w.action), _formAction);
    else {
        char defAct[48];
        snprintf(defAct, sizeof(defAct), "/api/btn?id=%u", w.id);
        copyTrunc(w.action, sizeof(w.action), defAct);
    }
    if (method && method[0]) copyTrunc(w.method, sizeof(w.method), method);
    else if (_formMethod[0]) copyTrunc(w.method, sizeof(w.method), _formMethod);
    else copyTrunc(w.method, sizeof(w.method), "POST");
    Serial.printf("[HTML] +W[%d] type=%u id=%u flags=0x%02X label='%s' action='%s'\n",
                  _widgetCount, static_cast<unsigned>(w.type), w.id, w.flags, w.label, w.action);
    ++_widgetCount;
}

void CgbHtmlControl::densityPackButtons() {
    // Pack consecutive plain (non-circle) buttons/toggles side-by-side so more fit on-screen
    for (int i = 0; i + 1 < _widgetCount; ++i) {
        Widget &a = _widgets[i];
        Widget &b = _widgets[i + 1];
        bool aBtn = (a.type == WidgetType::BUTTON || a.type == WidgetType::TOGGLE) &&
                    !(a.flags & F_CIRCLE);
        bool bBtn = (b.type == WidgetType::BUTTON || b.type == WidgetType::TOGGLE) &&
                    !(b.flags & F_CIRCLE);
        if (aBtn && bBtn) {
            a.flags |= F_HALF;
            b.flags |= F_HALF;
            ++i; // skip pair partner
        }
    }
}

void CgbHtmlControl::logParsedWidgets() const {
    Serial.printf("[HTML] parsed widgets=%d skipped=%d bytes=%d contentH=%d viewportH=%d cap=%d\n",
                  _widgetCount, _skippedTags, _htmlBytes, _contentHeight, kViewportH,
                  _hitWidgetCap ? 1 : 0);
    for (int i = 0; i < _widgetCount; ++i) {
        const Widget &w = _widgets[i];
        Serial.printf("[HTML]  [%d] y=%d h=%d type=%u '%s'\n",
                      i, w.y, w.h, static_cast<unsigned>(w.type), w.label);
    }
}

bool CgbHtmlControl::parseHtml(const char *html, size_t len) {
    _widgetCount = 0;
    _skippedTags = 0;
    _hitWidgetCap = false;
    _htmlBytes = static_cast<int>(len);
    _title[0] = '\0';
    _formAction[0] = '\0';
    copyTrunc(_formMethod, sizeof(_formMethod), "POST");
    if (!html || len == 0) return false;

    const char *end = html + len;

    // Title
    size_t tlen = 0;
    const char *tTag = findTag(html, end, "title", &tlen);
    if (tTag) {
        innerText(tagEnd(tTag, tlen), "title", _title, sizeof(_title));
    }
    if (!_title[0]) {
        const char *h1 = findTag(html, end, "h1", &tlen);
        if (h1) innerText(tagEnd(h1, tlen), "h1", _title, sizeof(_title));
    }
    if (!_title[0]) copyTrunc(_title, sizeof(_title), "DEVICE");

    // Optional outer form defaults
    const char *form = findTag(html, end, "form", &tlen);
    if (form) {
        char act[48] = {}, meth[8] = {};
        attrEq(form, tlen, "action", act, sizeof(act));
        attrEq(form, tlen, "method", meth, sizeof(meth));
        if (act[0]) copyTrunc(_formAction, sizeof(_formAction), act);
        if (meth[0]) {
            for (char *p = meth; *p; ++p) *p = static_cast<char>(toupper(static_cast<unsigned char>(*p)));
            copyTrunc(_formMethod, sizeof(_formMethod), meth);
        }
    }

    const char *p = html;
    while (p < end && _widgetCount < MAX_WIDGETS) {
        const char *lt = static_cast<const char *>(memchr(p, '<', static_cast<size_t>(end - p)));
        if (!lt) break;
        size_t tagLen = 0;
        const char *gt = static_cast<const char *>(memchr(lt, '>', static_cast<size_t>(end - lt)));
        if (!gt) break;
        tagLen = static_cast<size_t>(gt - lt + 1);
        const char *tag = lt;
        p = gt + 1;

        auto readFlags = [&](uint8_t &flags, uint16_t &color565) {
            flags = 0;
            color565 = 0;
            char cls[64] = {}, color[16] = {};
            attrEq(tag, tagLen, "class", cls, sizeof(cls));
            attrEq(tag, tagLen, "data-color", color, sizeof(color));
            if (classHas(cls, "circle")) flags |= F_CIRCLE;
            if (classHas(cls, "half") || classHas(cls, "half-width")) flags |= F_HALF;
            if (classHas(cls, "accent")) flags |= F_ACCENT;
            if (color[0]) {
                color565 = parseHexColor(color);
                if (color565) flags |= F_COLOR;
            }
        };

        if (tagLen > 7 && strncasecmp(tag + 1, "button", 6) == 0 &&
            (tag[7] == '>' || isspace(static_cast<unsigned char>(tag[7])) || tag[7] == '/')) {
            char id[24] = {}, action[48] = {}, method[8] = {}, href[48] = {}, label[24] = {};
            char aria[24] = {}, title[24] = {}, valueStr[32] = {};
            uint8_t flags = 0;
            uint16_t color565 = 0;
            attrEq(tag, tagLen, "data-id", id, sizeof(id));
            if (!id[0]) attrEq(tag, tagLen, "id", id, sizeof(id));
            if (!id[0]) attrEq(tag, tagLen, "name", id, sizeof(id));
            attrEq(tag, tagLen, "data-action", action, sizeof(action));
            attrEq(tag, tagLen, "data-method", method, sizeof(method));
            attrEq(tag, tagLen, "formaction", href, sizeof(href));
            if (!href[0]) attrEq(tag, tagLen, "href", href, sizeof(href));
            attrEq(tag, tagLen, "aria-label", aria, sizeof(aria));
            attrEq(tag, tagLen, "title", title, sizeof(title));
            attrEq(tag, tagLen, "value", valueStr, sizeof(valueStr));
            readFlags(flags, color565);
            innerText(p, "button", label, sizeof(label));
            if (!label[0] && valueStr[0]) copyTrunc(label, sizeof(label), valueStr);
            if (!label[0] && aria[0]) copyTrunc(label, sizeof(label), aria);
            if (!label[0] && title[0]) copyTrunc(label, sizeof(label), title);
            if (!action[0] && href[0]) copyTrunc(action, sizeof(action), href);
            char cls[64] = {};
            attrEq(tag, tagLen, "class", cls, sizeof(cls));
            WidgetType wt = classHas(cls, "toggle") ? WidgetType::TOGGLE : WidgetType::BUTTON;
            char checked[8] = {};
            int16_t val = 0;
            if (attrEq(tag, tagLen, "aria-pressed", checked, sizeof(checked)) &&
                (ieq(checked, "true") || ieq(checked, "1"))) val = 1;
            if (classHas(cls, "on")) val = 1;
            addWidget(wt, id, label, action, method[0] ? method : "POST",
                      0, 1, 1, val, "", flags, color565);
            continue;
        }

        // <a href="/api/...">LABEL</a> treated as button when it looks like a control
        if (tagLen > 3 && (tag[1] == 'a' || tag[1] == 'A') &&
            (tag[2] == '>' || isspace(static_cast<unsigned char>(tag[2])))) {
            char href[48] = {}, id[24] = {}, action[48] = {}, label[24] = {}, cls[64] = {};
            uint8_t flags = 0;
            uint16_t color565 = 0;
            attrEq(tag, tagLen, "href", href, sizeof(href));
            attrEq(tag, tagLen, "data-id", id, sizeof(id));
            attrEq(tag, tagLen, "data-action", action, sizeof(action));
            attrEq(tag, tagLen, "class", cls, sizeof(cls));
            readFlags(flags, color565);
            bool looksCtrl = action[0] || id[0] || classHas(cls, "button") || classHas(cls, "btn") ||
                             classHas(cls, "circle") || classHas(cls, "toggle") ||
                             (href[0] == '/') || cgbStrCaseStr(href, "api");
            if (looksCtrl) {
                innerText(p, "a", label, sizeof(label));
                if (!action[0] && href[0] && href[0] != '#') copyTrunc(action, sizeof(action), href);
                WidgetType wt = classHas(cls, "toggle") ? WidgetType::TOGGLE : WidgetType::BUTTON;
                // SoftAP handlers are usually POST — default POST even for <a>
                addWidget(wt, id, label[0] ? label : "LINK", action, "POST",
                          0, 1, 1, 0, "", flags, color565);
            } else {
                ++_skippedTags;
            }
            continue;
        }

        if (tagLen > 6 && strncasecmp(tag + 1, "input", 5) == 0 &&
            (tag[6] == '>' || isspace(static_cast<unsigned char>(tag[6])) || tag[6] == '/')) {
            char type[16] = {}, id[24] = {}, action[48] = {}, method[8] = {};
            char label[24] = {}, valueStr[32] = {}, minS[12] = {}, maxS[12] = {}, stepS[12] = {};
            uint8_t flags = 0;
            uint16_t color565 = 0;
            attrEq(tag, tagLen, "type", type, sizeof(type));
            attrEq(tag, tagLen, "data-id", id, sizeof(id));
            if (!id[0]) attrEq(tag, tagLen, "id", id, sizeof(id));
            if (!id[0]) attrEq(tag, tagLen, "name", id, sizeof(id));
            attrEq(tag, tagLen, "data-action", action, sizeof(action));
            if (!action[0]) attrEq(tag, tagLen, "formaction", action, sizeof(action));
            attrEq(tag, tagLen, "data-method", method, sizeof(method));
            attrEq(tag, tagLen, "data-label", label, sizeof(label));
            if (!label[0]) attrEq(tag, tagLen, "aria-label", label, sizeof(label));
            if (!label[0]) attrEq(tag, tagLen, "title", label, sizeof(label));
            if (!label[0]) attrEq(tag, tagLen, "name", label, sizeof(label));
            attrEq(tag, tagLen, "value", valueStr, sizeof(valueStr));
            attrEq(tag, tagLen, "min", minS, sizeof(minS));
            attrEq(tag, tagLen, "max", maxS, sizeof(maxS));
            attrEq(tag, tagLen, "step", stepS, sizeof(stepS));
            readFlags(flags, color565);

            if (ieq(type, "hidden") || ieq(type, "file") || ieq(type, "password") ||
                ieq(type, "image") || ieq(type, "file")) {
                ++_skippedTags;
                continue;
            }

            if (ieq(type, "checkbox")) {
                bool checked = (cgbStrCaseStr(tag, "checked") != nullptr);
                if (!label[0]) copyTrunc(label, sizeof(label), id[0] ? id : "TOGGLE");
                addWidget(WidgetType::TOGGLE, id, label, action, method[0] ? method : "POST",
                          0, 1, 1, checked ? 1 : 0, "", flags, color565);
            } else if (ieq(type, "range")) {
                int16_t mn = minS[0] ? static_cast<int16_t>(atoi(minS)) : 0;
                int16_t mx = maxS[0] ? static_cast<int16_t>(atoi(maxS)) : 100;
                int16_t st = stepS[0] ? static_cast<int16_t>(atoi(stepS)) : 1;
                int16_t val = valueStr[0] ? static_cast<int16_t>(atoi(valueStr)) : mn;
                if (!label[0]) copyTrunc(label, sizeof(label), id[0] ? id : "SLIDER");
                addWidget(WidgetType::SLIDER, id, label, action, method[0] ? method : "POST",
                          mn, mx, st, val, "", flags & (F_ACCENT | F_HALF), 0);
            } else if (ieq(type, "button") || ieq(type, "submit") || ieq(type, "reset")) {
                // Common DIY pattern: <input type="button" value="LED ON">
                if (!label[0] && valueStr[0]) copyTrunc(label, sizeof(label), valueStr);
                if (!label[0]) copyTrunc(label, sizeof(label), id[0] ? id : "BTN");
                addWidget(WidgetType::BUTTON, id, label, action, method[0] ? method : "POST",
                          0, 1, 1, 0, "", flags, color565);
            } else if (ieq(type, "text") || type[0] == '\0' || ieq(type, "search") ||
                       ieq(type, "number") || ieq(type, "tel") || ieq(type, "url")) {
                if (!label[0]) copyTrunc(label, sizeof(label), id[0] ? id : "INPUT");
                addWidget(WidgetType::TEXTIN, id, label, action, method[0] ? method : "POST",
                          0, 0, 1, 0, valueStr, flags & (F_HALF | F_ACCENT), 0);
            } else {
                Serial.printf("[HTML] SKIP input type='%s'\n", type[0] ? type : "(empty)");
                ++_skippedTags;
            }
            continue;
        }

        // <div class="value" data-id=...>text</div> or <span data-id=...>
        bool isDiv = (tagLen > 4 && strncasecmp(tag + 1, "div", 3) == 0 &&
                      (tag[4] == '>' || isspace(static_cast<unsigned char>(tag[4]))));
        bool isSpan = (tagLen > 5 && strncasecmp(tag + 1, "span", 4) == 0 &&
                       (tag[5] == '>' || isspace(static_cast<unsigned char>(tag[5]))));
        if (isDiv || isSpan) {
            char cls[64] = {}, id[24] = {}, label[24] = {}, text[32] = {};
            attrEq(tag, tagLen, "class", cls, sizeof(cls));
            attrEq(tag, tagLen, "data-id", id, sizeof(id));
            attrEq(tag, tagLen, "data-label", label, sizeof(label));
            bool isValue = classHas(cls, "value") || (id[0] && isSpan) ||
                           classHas(cls, "status") || classHas(cls, "telemetry");
            if (!isValue) continue;
            innerText(p, isDiv ? "div" : "span", text, sizeof(text));
            if (!label[0]) copyTrunc(label, sizeof(label), id[0] ? id : "VALUE");
            addWidget(WidgetType::VALUE, id, label, "", "GET", 0, 0, 1, 0, text,
                      classHas(cls, "half") ? F_HALF : 0, 0);
            continue;
        }
    }

    densityPackButtons();
    rebuildLayout();
    logParsedWidgets();
    return _widgetCount > 0;
}

void CgbHtmlControl::rebuildLayout() {
    // Dense layout: fit more controls; pad bottom so last rows can scroll above footer
    const int circleFull = (_widgetCount >= 8) ? 72 : ((_widgetCount >= 6) ? 80 : ((_widgetCount >= 4) ? 92 : ((_widgetCount >= 3) ? 104 : 118)));
    const int circleHalf = (_widgetCount >= 8) ? 70 : ((_widgetCount >= 6) ? 76 : ((_widgetCount >= 4) ? 86 : ((_widgetCount >= 3) ? 96 : 108)));

    auto heightOf = [&](const Widget &item, bool paired) -> int {
        if ((item.type == WidgetType::BUTTON || item.type == WidgetType::TOGGLE) &&
            (item.flags & F_CIRCLE)) {
            return paired ? circleHalf : circleFull;
        }
        switch (item.type) {
            case WidgetType::SLIDER: return 62;
            case WidgetType::VALUE:  return 42;
            case WidgetType::TEXTIN: return 42;
            default: return 40; // plain buttons
        }
    };

    int y = 0;
    int i = 0;
    while (i < _widgetCount) {
        Widget &w = _widgets[i];
        bool canHalf = (w.flags & F_HALF) != 0 &&
                       w.type != WidgetType::SLIDER;
        if (canHalf && i + 1 < _widgetCount) {
            Widget &w2 = _widgets[i + 1];
            bool canHalf2 = (w2.flags & F_HALF) != 0 &&
                            w2.type != WidgetType::SLIDER;
            if (canHalf2) {
                int h1 = heightOf(w, true);
                int h2 = heightOf(w2, true);
                int rowH = (h1 > h2) ? h1 : h2;
                w.x = kContentX; w.y = y; w.w = kHalfW; w.h = rowH;
                w2.x = kContentX + kHalfW + kHalfGap; w2.y = y; w2.w = kHalfW; w2.h = rowH;
                y += rowH + kRowGap;
                i += 2;
                continue;
            }
        }
        int h = heightOf(w, false);
        w.x = kContentX; w.y = y; w.w = kContentW; w.h = h;
        y += h + kRowGap;
        ++i;
    }
    int stackH = (y > 0) ? (y - kRowGap) : 0;
    // Always add pad when there is content so lower widgets can scroll into tap-safe zone
    _contentHeight = (stackH > 0) ? (stackH + kScrollPadBottom) : 0;
    int maxScroll = (_contentHeight > kViewportH) ? (_contentHeight - kViewportH) : 0;
    if (_scrollY > maxScroll) _scrollY = maxScroll;
    if (_scrollY < 0) _scrollY = 0;
}

bool CgbHtmlControl::loadHtml(const char *html, size_t len, const char *baseHost, bool looseDetect) {
    reset();
    if (baseHost && baseHost[0]) copyTrunc(_host, sizeof(_host), baseHost);
    if (!html || len == 0) {
        copyTrunc(_lastError, sizeof(_lastError), "EMPTY");
        return false;
    }
    // Prefer dialect fingerprint, but SoftAP pages may omit markers —
    // still attempt parse and accept if widgets appear.
    const bool fingerprint = looksLikeCgbControl(html, len, looseDetect);
    if (!parseHtml(html, len) || _widgetCount <= 0) {
        copyTrunc(_lastError, sizeof(_lastError), fingerprint ? "PARSE" : "NO CTRL");
        _widgetCount = 0;
        _active = false;
        return false;
    }
    if (!fingerprint && !looseDetect) {
        // Strict mode: reject accidental router admin pages without dialect attrs
        _widgetCount = 0;
        _active = false;
        copyTrunc(_lastError, sizeof(_lastError), "NO CTRL");
        return false;
    }
    if (!fingerprint && looseDetect) {
        Serial.printf("[HTML] loose accept widgets=%d title=%s\n", _widgetCount, _title);
    }
    _active = true;
    _dirty = true;
    _scrollY = 0;
    _lastError[0] = '\0';
    _lastHttpCode = 200;
    if (_contentHeight > kViewportH) {
        char tip[40];
        snprintf(tip, sizeof(tip), "SCROLL %d CTRLS", _widgetCount);
        copyTrunc(_toast, sizeof(_toast), tip);
        _toastUntilMs = millis() + 2200;
    } else if (_hitWidgetCap) {
        copyTrunc(_toast, sizeof(_toast), "MAX 24 WIDGETS");
        _toastUntilMs = millis() + 2200;
    }
    return true;
}

bool CgbHtmlControl::fetchFromSoftAp(const char *hostIp, bool looseDetect) {
    _lastError[0] = '\0';
    _lastHttpCode = 0;
    if (WiFi.status() != WL_CONNECTED) {
        copyTrunc(_lastError, sizeof(_lastError), "NO WIFI");
        return false;
    }
    if (hostIp && hostIp[0]) copyTrunc(_host, sizeof(_host), hostIp);

    static char buf[MAX_HTML + 1];
    auto tryGet = [&](const char *path) -> int {
        WiFiClient client;
        HTTPClient http;
        char url[96];
        snprintf(url, sizeof(url), "http://%s%s", _host, path);
        http.setTimeout(3500);
        http.setReuse(false);
        Serial.printf("[HTML] GET %s\n", url);
        // Explicit WiFiClient is more reliable to SoftAP than URL-only begin()
        if (!http.begin(client, url)) {
            copyTrunc(_lastError, sizeof(_lastError), "BEGIN FAIL");
            return -1;
        }
        http.addHeader("Connection", "close");
        int code = http.GET();
        _lastHttpCode = code;
        if (code == 200) {
            // getString() handles Content-Length and chunked SoftAP responses reliably
            String body = http.getString();
            http.end();
            size_t got = body.length();
            if (got == 0) {
                copyTrunc(_lastError, sizeof(_lastError), "EMPTY");
                return 0;
            }
            if (got > MAX_HTML) got = MAX_HTML;
            memcpy(buf, body.c_str(), got);
            buf[got] = '\0';
            Serial.printf("[HTML] body %u bytes from %s%s\n",
                          static_cast<unsigned>(got), _host, path);
            if (loadHtml(buf, got, _host, looseDetect)) return static_cast<int>(got);
            // loadHtml set _lastError (PARSE / NO CTRL)
            return 0;
        }
        http.end();
        if (code > 0) {
            snprintf(_lastError, sizeof(_lastError), "HTTP %d", code);
            return -code;
        }
        copyTrunc(_lastError, sizeof(_lastError), "HTTP FAIL");
        return -1;
    };

    int r = tryGet("/");
    if (r > 0) return true;
    // Remember first error, but still try index.html
    char firstErr[32];
    copyTrunc(firstErr, sizeof(firstErr), _lastError);
    int firstCode = _lastHttpCode;

    r = tryGet("/index.html");
    if (r > 0) return true;

    if (_lastError[0] == '\0' || strcmp(_lastError, "EMPTY") == 0 ||
        strcmp(_lastError, "NO CTRL") == 0 || strcmp(_lastError, "PARSE") == 0) {
        // keep parse/empty detail
    } else if (firstErr[0]) {
        copyTrunc(_lastError, sizeof(_lastError), firstErr);
        _lastHttpCode = firstCode;
    }
    if (_lastError[0] == '\0') copyTrunc(_lastError, sizeof(_lastError), "NO PAGE");
    return false;
}

bool CgbHtmlControl::applyJsonState(const char *json, size_t len) {
    if (!json || len < 2) return false;
    // Tiny extractor: "id":N|"id":"name", "value":N, "text":"..."
    char idTok[24] = {};
    int value = INT16_MIN;
    char text[32] = {};
    bool got = false;

    const char *p = cgbStrCaseStr(json, "\"id\"");
    if (p) {
        p = strchr(p + 4, ':');
        if (p) {
            ++p;
            while (*p && isspace(static_cast<unsigned char>(*p))) ++p;
            if (*p == '"') {
                ++p;
                size_t n = 0;
                while (*p && *p != '"' && n + 1 < sizeof(idTok)) idTok[n++] = *p++;
                idTok[n] = '\0';
            } else {
                snprintf(idTok, sizeof(idTok), "%d", atoi(p));
            }
            got = true;
        }
    }
    p = cgbStrCaseStr(json, "\"value\"");
    if (p) {
        p = strchr(p + 7, ':');
        if (p) {
            value = atoi(p + 1);
            got = true;
        }
    }
    p = cgbStrCaseStr(json, "\"text\"");
    if (p) {
        p = strchr(p + 6, ':');
        if (p) {
            ++p;
            while (*p && isspace(static_cast<unsigned char>(*p))) ++p;
            if (*p == '"') {
                ++p;
                size_t n = 0;
                while (*p && *p != '"' && n + 1 < sizeof(text)) text[n++] = *p++;
                text[n] = '\0';
                got = true;
            }
        }
    }
    if (!got) return false;

    for (int i = 0; i < _widgetCount; ++i) {
        Widget &w = _widgets[i];
        bool match = false;
        if (idTok[0]) {
            char idNum[8];
            snprintf(idNum, sizeof(idNum), "%u", w.id);
            if (strcmp(idTok, idNum) == 0 || strcasecmp(idTok, w.label) == 0) match = true;
            // also match original string ids via label/action containing id
            if (!match && strstr(w.action, idTok)) match = true;
        }
        if (!match && _widgetCount == 1) match = true;
        if (!match) continue;
        if (value != INT16_MIN) w.value = static_cast<int16_t>(value);
        if (text[0]) copyTrunc(w.text, sizeof(w.text), text);
        _dirty = true;
        return true;
    }
    // Array of states: apply all {"id":..,"value":..} loosely by rescanning
    return false;
}

bool CgbHtmlControl::applyResponseBody(const char *body, size_t len) {
    if (!body || len == 0) return false;
    while (len > 0 && isspace(static_cast<unsigned char>(body[0]))) {
        ++body; --len;
    }
    if (len > 0 && (body[0] == '{' || body[0] == '[')) {
        return applyJsonState(body, len);
    }
    if (looksLikeCgbControl(body, len, true) || cgbStrCaseStr(body, "<button") ||
        cgbStrCaseStr(body, "data-id") || cgbStrCaseStr(body, "<input")) {
        char hostCopy[24];
        copyTrunc(hostCopy, sizeof(hostCopy), _host);
        return loadHtml(body, len, hostCopy, true);
    }
    return false;
}

bool CgbHtmlControl::postWidget(Widget &w, bool refreshAfter) {
    (void)refreshAfter;
    if (WiFi.status() != WL_CONNECTED) {
        copyTrunc(_toast, sizeof(_toast), "WI-FI LOST");
        _toastUntilMs = millis() + 1800;
        Serial.println("[HTML] postWidget: WI-FI LOST");
        return false;
    }

    char url[96];
    const char *path = w.action[0] ? w.action : "/api/btn";
    if (path[0] == '/') {
        snprintf(url, sizeof(url), "http://%s%s", _host, path);
    } else if (strncmp(path, "http://", 7) == 0) {
        copyTrunc(url, sizeof(url), path);
    } else {
        snprintf(url, sizeof(url), "http://%s/%s", _host, path);
    }

    // SoftAP DIY pages almost always expect POST; only honor explicit GET
    bool isGet = ieq(w.method, "GET");
    char body[96] = {};
    if (w.type == WidgetType::TOGGLE || w.type == WidgetType::SLIDER) {
        snprintf(body, sizeof(body), "id=%u&value=%d", w.id, static_cast<int>(w.value));
    } else if (w.type == WidgetType::TEXTIN) {
        snprintf(body, sizeof(body), "id=%u&text=%s", w.id, w.text);
    } else {
        snprintf(body, sizeof(body), "id=%u&value=1", w.id);
    }

    WiFiClient client;
    HTTPClient http;
    http.setTimeout(3000);
    http.setReuse(false);

    String fullUrl = url;
    if (isGet) {
        if (strchr(url, '?')) fullUrl += "&";
        else fullUrl += "?";
        fullUrl += body;
    }

    Serial.printf("[HTML] EVT %s %s body='%s'\n",
                  isGet ? "GET" : "POST", fullUrl.c_str(), isGet ? "" : body);

    if (!http.begin(client, fullUrl)) {
        copyTrunc(_toast, sizeof(_toast), "HTTP BEGIN");
        _toastUntilMs = millis() + 1500;
        _dirty = true;
        return false;
    }

    int code = -1;
    if (isGet) {
        code = http.GET();
    } else {
        http.addHeader("Content-Type", "application/x-www-form-urlencoded");
        http.addHeader("Connection", "close");
        code = http.POST(body);
    }
    _lastHttpCode = code;

    bool ok = (code >= 200 && code < 300);
    if (ok) {
        String resp = http.getString();
        http.end();
        if (resp.length() > 0) {
            applyResponseBody(resp.c_str(), resp.length());
        }
        copyTrunc(_toast, sizeof(_toast), "OK");
        _toastUntilMs = millis() + 600;
        Serial.printf("[HTML] EVT OK http=%d resp=%uB\n", code, static_cast<unsigned>(resp.length()));
    } else {
        http.end();
        // If GET failed on SoftAP, retry once as POST (common DIY mismatch)
        if (isGet) {
            Serial.println("[HTML] GET failed → retry POST");
            copyTrunc(w.method, sizeof(w.method), "POST");
            return postWidget(w, false);
        }
        char msg[24];
        snprintf(msg, sizeof(msg), "HTTP %d", code);
        copyTrunc(_toast, sizeof(_toast), msg);
        _toastUntilMs = millis() + 1600;
        Serial.printf("[HTML] EVT FAIL http=%d\n", code);
    }
    _dirty = true;
    return ok;
}

bool CgbHtmlControl::update() {
    bool dirty = _dirty;
    _dirty = false;
    uint32_t now = millis();
    if (_toastUntilMs != 0 && static_cast<int32_t>(now - _toastUntilMs) >= 0) {
        _toastUntilMs = 0;
        _toast[0] = '\0';
        dirty = true;
    }
    return dirty;
}

void CgbHtmlControl::applySliderFromX(Widget &w, int touchX, bool forceSend) {
    int trackX = w.x + 56;
    int trackW = w.w - 112;
    if (trackW <= 0) return;
    int cx = touchX;
    if (cx < trackX) cx = trackX;
    if (cx > trackX + trackW) cx = trackX + trackW;
    int32_t span = static_cast<int32_t>(w.maxVal) - static_cast<int32_t>(w.minVal);
    int16_t newVal = w.minVal;
    if (span > 0) {
        int32_t raw = w.minVal + ((static_cast<int32_t>(cx - trackX) * span + trackW / 2) / trackW);
        int16_t step = (w.step > 0) ? w.step : 1;
        int32_t snapped = w.minVal + (((raw - w.minVal) + step / 2) / step) * step;
        if (snapped < w.minVal) snapped = w.minVal;
        if (snapped > w.maxVal) snapped = w.maxVal;
        newVal = static_cast<int16_t>(snapped);
    }
    uint32_t now = millis();
    if (newVal != w.value || forceSend) {
        w.value = newVal;
        _dirty = true;
        if (forceSend || (now - _lastSliderTxMs) >= kSliderThrottleMs) {
            _lastSliderTxMs = now;
            postWidget(w, false);
        }
    }
}

int CgbHtmlControl::maxScrollY() const {
    return (_contentHeight > kViewportH) ? (_contentHeight - kViewportH) : 0;
}

int CgbHtmlControl::pageStep() const {
    int maxS = maxScrollY();
    if (maxS <= 0) return kViewportH;
    // Prefer nearly-full viewport pages; if barely overflowing, one DOWN reaches end
    int step = kViewportH - 48;
    if (step > maxS) step = maxS;
    if (step < 72) step = (maxS < 72) ? maxS : 72;
    return step;
}

void CgbHtmlControl::clearPressState() {
    _dragSliderIdx = -1;
    _heldBtnIdx = -1;
    _pressIdx = -1;
    _chromePress = Chrome::NONE;
    _pressConsumed = false;
    _dragScrollLastY = -1;
}

int CgbHtmlControl::widgetAtPoint(int px, int py) const {
    if (py < kViewportTop || py >= kViewportBot) return -1;
    for (int i = 0; i < _widgetCount; ++i) {
        const Widget &w = _widgets[i];
        int sy = kViewportTop + w.y - _scrollY;
        if (sy + w.h <= kViewportTop || sy >= kViewportBot) continue;
        bool circle = (w.flags & F_CIRCLE) != 0 &&
                      (w.type == WidgetType::BUTTON || w.type == WidgetType::TOGGLE);
        bool hit = circle ? hitCircle(px, py, w.x, sy, w.w, w.h)
                          : hitRect(px, py, w.x, sy, w.w, w.h);
        if (hit) return i;
    }
    return -1;
}

CgbHtmlControl::Chrome CgbHtmlControl::chromeAtPoint(int px, int py) const {
    if (hitRect(px, py, kEscX, kEscY, kEscW, kEscH)) return Chrome::ESC;
    if (hitRect(px, py, kReloadX, kReloadY, kReloadW, kReloadH)) return Chrome::RELOAD;
    if (maxScrollY() > 0) {
        if (hitRect(px, py, kUpX, kUpY, kUpW, kUpH)) return Chrome::UP;
        if (hitRect(px, py, kDownX, kDownY, kDownW, kDownH)) return Chrome::DOWN;
        // Center page label also pages down (discoverable tap target)
        if (hitRect(px, py, kPageX, kPageY, kPageW, kPageH)) return Chrome::DOWN;
    }
    return Chrome::NONE;
}

bool CgbHtmlControl::fireChrome(Chrome chrome) {
    switch (chrome) {
        case Chrome::ESC:
            Serial.println("[HTML] chrome ESC");
            close();
            return true;
        case Chrome::RELOAD: {
            Serial.printf("[HTML] chrome RELOAD host=%s\n", _host);
            copyTrunc(_toast, sizeof(_toast), "RELOAD...");
            _toastUntilMs = millis() + 1200;
            _dirty = true;
            char hostCopy[24];
            copyTrunc(hostCopy, sizeof(hostCopy), _host);
            bool ok = fetchFromSoftAp(hostCopy, true);
            if (ok) {
                copyTrunc(_toast, sizeof(_toast), "RELOADED");
                _toastUntilMs = millis() + 900;
                Serial.printf("[HTML] RELOAD OK widgets=%d contentH=%d\n",
                              _widgetCount, _contentHeight);
            } else {
                char msg[32];
                snprintf(msg, sizeof(msg), "%s", _lastError[0] ? _lastError : "RELOAD FAIL");
                copyTrunc(_toast, sizeof(_toast), msg);
                _toastUntilMs = millis() + 1800;
                Serial.printf("[HTML] RELOAD FAIL err=%s http=%d\n",
                              _lastError, _lastHttpCode);
            }
            _dirty = true;
            return false;
        }
        case Chrome::UP: {
            int maxS = maxScrollY();
            int before = _scrollY;
            _scrollY -= pageStep();
            if (_scrollY < 0) _scrollY = 0;
            _dirty = true;
            Serial.printf("[HTML] chrome UP scroll %d -> %d (max=%d)\n", before, _scrollY, maxS);
            return false;
        }
        case Chrome::DOWN: {
            int maxS = maxScrollY();
            int before = _scrollY;
            _scrollY += pageStep();
            if (_scrollY > maxS) _scrollY = maxS;
            _dirty = true;
            Serial.printf("[HTML] chrome DOWN scroll %d -> %d (max=%d)\n", before, _scrollY, maxS);
            return false;
        }
        default:
            return false;
    }
}

void CgbHtmlControl::fireWidget(Widget &w) {
    switch (w.type) {
        case WidgetType::BUTTON:
            Serial.printf("[HTML] fire BUTTON id=%u '%s'\n", w.id, w.label);
            postWidget(w, true);
            break;
        case WidgetType::TOGGLE:
            w.value = (w.value == 0) ? 1 : 0;
            Serial.printf("[HTML] fire TOGGLE id=%u -> %d\n", w.id, static_cast<int>(w.value));
            postWidget(w, true);
            _dirty = true;
            break;
        case WidgetType::SLIDER:
            postWidget(w, false);
            break;
        case WidgetType::TEXTIN:
            _inputIdx = -1;
            for (int i = 0; i < _widgetCount; ++i) {
                if (&_widgets[i] == &w) { _inputIdx = static_cast<int8_t>(i); break; }
            }
            copyTrunc(_draft, sizeof(_draft), w.text);
            _draftLen = strlen(_draft);
            _kbPage = 0;
            _kbOpen = true;
            _dirty = true;
            break;
        default:
            break;
    }
}

bool CgbHtmlControl::handleTouch(const TouchEvent &ev) {
    if (!_active) return false;
    if (_kbOpen) return handleKeyboardTouch(ev);
    return handleControlTouch(ev);
}

bool CgbHtmlControl::handleKeyboardTouch(const TouchEvent &ev) {
    // No swipe-right exit while typing either — use BACK
    if (ev.type == GestureType::SWIPE_LEFT || ev.type == GestureType::SWIPE_RIGHT) {
        return false;
    }
    if (ev.type != GestureType::TAP) return false;
    if (hitRect(ev.x, ev.y, 16, 20, 92, 44)) {
        _kbOpen = false;
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 296, 20, 98, 44)) {
        if (_inputIdx >= 0 && _inputIdx < _widgetCount) {
            copyTrunc(_widgets[_inputIdx].text, sizeof(_widgets[_inputIdx].text), _draft);
            postWidget(_widgets[_inputIdx], true);
        }
        _kbOpen = false;
        _dirty = true;
        return false;
    }
    for (int r = 0; r < 3; ++r) {
        const char *rowStr = kKbRows[_kbPage][r];
        int len = static_cast<int>(strlen(rowStr));
        int ry = 178 + r * 62;
        int kw = (len == 10) ? 36 : 40;
        int gap = 3;
        int totalW = len * kw + (len - 1) * gap;
        int startX = (410 - totalW) / 2;
        if (ev.y >= ry && ev.y < ry + 54) {
            for (int c = 0; c < len; ++c) {
                int kx = startX + c * (kw + gap);
                if (ev.x >= kx && ev.x < kx + kw) {
                    if (_draftLen + 1 < sizeof(_draft)) {
                        _draft[_draftLen++] = rowStr[c];
                        _draft[_draftLen] = '\0';
                        _dirty = true;
                    }
                    return false;
                }
            }
        }
    }
    if (hitRect(ev.x, ev.y, 14, 366, 92, 56)) {
        _kbPage = static_cast<uint8_t>((_kbPage + 1) % 3);
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 112, 366, 116, 56)) {
        if (_draftLen + 1 < sizeof(_draft)) {
            _draft[_draftLen++] = ' ';
            _draft[_draftLen] = '\0';
            _dirty = true;
        }
        return false;
    }
    if (hitRect(ev.x, ev.y, 234, 366, 82, 56)) {
        if (_draftLen > 0) {
            _draft[--_draftLen] = '\0';
            _dirty = true;
        }
        return false;
    }
    if (hitRect(ev.x, ev.y, 322, 366, 74, 56)) {
        _draft[0] = '\0';
        _draftLen = 0;
        _dirty = true;
        return false;
    }
    return false;
}

bool CgbHtmlControl::handleControlTouch(const TouchEvent &ev) {
    // --- DRAG (HW emits DRAG on finger-down and moves) ---
    if (ev.type == GestureType::DRAG) {
        // Capture chrome OR widget on first sample — chrome must win so footer/header
        // taps aren't lost when lift becomes RELEASE instead of TAP.
        if (_chromePress == Chrome::NONE && _pressIdx < 0 && _dragSliderIdx < 0) {
            _chromePress = chromeAtPoint(ev.startX, ev.startY);
            _pressIdx = (_chromePress == Chrome::NONE)
                            ? static_cast<int8_t>(widgetAtPoint(ev.startX, ev.startY))
                            : static_cast<int8_t>(-1);
            _pressConsumed = false;
            _dragScrollLastY = -1;
        }

        // Chrome press: never steal into slider/scroll; wait for TAP/RELEASE
        if (_chromePress != Chrome::NONE) {
            return false;
        }

        // Locked slider drag: horizontal motion always adjusts value, never exits
        if (_dragSliderIdx >= 0 && _dragSliderIdx < _widgetCount) {
            applySliderFromX(_widgets[_dragSliderIdx], ev.x, false);
            _pressConsumed = true;
            return false;
        }

        const int dx = ev.x - ev.startX;
        const int dy = ev.y - ev.startY;

        // Slider locks only on horizontal-dominant moves — vertical drag must scroll
        if (_pressIdx >= 0 && _pressIdx < _widgetCount &&
            _widgets[_pressIdx].type == WidgetType::SLIDER) {
            if (abs(dx) >= 10 && abs(dx) > abs(dy)) {
                _dragSliderIdx = _pressIdx;
                _pressConsumed = true;
                applySliderFromX(_widgets[_dragSliderIdx], ev.x, false);
                return false;
            }
        }

        // Vertical content scroll (finger drag). Easy threshold so bottom rows are reachable.
        int maxScroll = maxScrollY();
        if (maxScroll > 0 && abs(dy) >= 8 && abs(dy) >= abs(dx)) {
            int prevY = (_dragScrollLastY >= 0) ? _dragScrollLastY : ev.startY;
            int dyFinger = ev.y - prevY;
            _scrollY -= dyFinger;
            if (_scrollY < 0) _scrollY = 0;
            if (_scrollY > maxScroll) _scrollY = maxScroll;
            _dragScrollLastY = ev.y;
            _pressConsumed = true; // don't fire widget after intentional scroll
            _dirty = true;
            return false;
        }

        return false;
    }

    // --- Horizontal swipe: NEVER exit HTML CTRL (slider conflict) ---
    if (ev.type == GestureType::SWIPE_LEFT || ev.type == GestureType::SWIPE_RIGHT) {
        if (_dragSliderIdx >= 0 && _dragSliderIdx < _widgetCount) {
            applySliderFromX(_widgets[_dragSliderIdx], ev.x, true);
        } else if (_pressIdx >= 0 && _pressIdx < _widgetCount &&
                   _widgets[_pressIdx].type == WidgetType::SLIDER) {
            applySliderFromX(_widgets[_pressIdx], ev.x, true);
        } else if (!_pressConsumed && _chromePress != Chrome::NONE) {
            // Slight horizontal jitter on RELOAD/UP/DOWN still counts as chrome tap
            bool leave = fireChrome(_chromePress);
            clearPressState();
            return leave;
        }
        clearPressState();
        return false;
    }

    if (ev.type == GestureType::SWIPE_UP || ev.type == GestureType::SWIPE_DOWN) {
        // Footer chrome press beats content swipe (paging buttons)
        if (!_pressConsumed && _chromePress != Chrome::NONE) {
            bool leave = fireChrome(_chromePress);
            clearPressState();
            return leave;
        }
        int maxScroll = maxScrollY();
        if (maxScroll > 0) {
            if (ev.type == GestureType::SWIPE_UP) {
                _scrollY += pageStep();
                if (_scrollY > maxScroll) _scrollY = maxScroll;
            } else {
                _scrollY -= pageStep();
                if (_scrollY < 0) _scrollY = 0;
            }
            _dirty = true;
            Serial.printf("[HTML] swipe scrollY=%d max=%d\n", _scrollY, maxScroll);
        }
        clearPressState();
        return false;
    }

    if (ev.type == GestureType::RELEASE) {
        bool leave = false;
        if (_dragSliderIdx >= 0 && _dragSliderIdx < _widgetCount) {
            applySliderFromX(_widgets[_dragSliderIdx], ev.x, true);
        } else if (!_pressConsumed && _chromePress != Chrome::NONE) {
            // Root cause of dead RELOAD/UP/DOWN: slight move → RELEASE, chrome was TAP-only
            leave = fireChrome(_chromePress);
        } else if (!_pressConsumed && _pressIdx >= 0 && _pressIdx < _widgetCount) {
            Widget &w = _widgets[_pressIdx];
            if (w.type == WidgetType::BUTTON || w.type == WidgetType::TOGGLE ||
                w.type == WidgetType::TEXTIN) {
                fireWidget(w);
            } else if (w.type == WidgetType::SLIDER) {
                applySliderFromX(w, ev.x, true);
            }
        }
        clearPressState();
        return leave;
    }

    if (ev.type != GestureType::TAP) return false;

    // Prefer finger-down chrome/widget so drift still hits the intended control
    Chrome chrome = (_chromePress != Chrome::NONE) ? _chromePress : chromeAtPoint(ev.x, ev.y);
    if (chrome != Chrome::NONE && !_pressConsumed) {
        bool leave = fireChrome(chrome);
        clearPressState();
        return leave;
    }

    int idx = (_pressIdx >= 0) ? static_cast<int>(_pressIdx) : widgetAtPoint(ev.x, ev.y);
    if (idx < 0) idx = widgetAtPoint(ev.x, ev.y);
    if (idx >= 0 && !_pressConsumed) {
        Widget &w = _widgets[idx];
        if (w.type == WidgetType::SLIDER) {
            int sy = kViewportTop + w.y - _scrollY;
            int16_t step = (w.step > 0) ? w.step : 1;
            if (hitRect(ev.x, ev.y, w.x, sy + 28, 52, w.h - 28)) {
                int32_t nv = static_cast<int32_t>(w.value) - step;
                if (nv < w.minVal) nv = w.minVal;
                w.value = static_cast<int16_t>(nv);
                postWidget(w, false);
            } else if (hitRect(ev.x, ev.y, w.x + w.w - 52, sy + 28, 52, w.h - 28)) {
                int32_t nv = static_cast<int32_t>(w.value) + step;
                if (nv > w.maxVal) nv = w.maxVal;
                w.value = static_cast<int16_t>(nv);
                postWidget(w, false);
            } else {
                applySliderFromX(w, ev.x, true);
            }
            _dirty = true;
        } else {
            fireWidget(w);
        }
    }
    clearPressState();
    return false;
}

void CgbHtmlControl::render(Canvas &c, const ColorTheme &theme) {
    if (_kbOpen) {
        renderKeyboard(c, theme);
        return;
    }

    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 22);

    // Top bar
    c.fillChamferRect(14, 14, 76, 44, 6, dark);
    c.drawChamferRect(14, 14, 76, 44, 6, 1, dim);
    c.drawTextCentered(52, 29, "ESC", 2, pri, 1);

    char tBuf[28];
    truncUtf8(tBuf, sizeof(tBuf), _title[0] ? _title : "HTML", 11);
    c.drawTextCentered(198, 29, tBuf, 2, pri, 1);

    c.fillChamferRect(298, 14, 98, 44, 6, dark);
    c.drawChamferRect(298, 14, 98, 44, 6, 1, pri);
    c.drawTextCentered(347, 29, "RELOAD", 2, pri, 1);
    c.drawHLine(16, 68, 378, dim);

    if (_widgetCount == 0) {
        c.drawTextCentered(205, 240, "NO CONTROLS", 2, dim, 1);
        return;
    }

    for (int i = 0; i < _widgetCount; ++i) {
        const Widget &w = _widgets[i];
        int sy = kViewportTop + w.y - _scrollY;
        if (sy + w.h <= kViewportTop || sy >= kViewportBot) continue;
        renderWidget(c, theme, w, sy);
    }

    c.fillRect(0, 0, c.width(), kViewportTop - 2, 0x0000);
    c.fillChamferRect(14, 14, 76, 44, 6, dark);
    c.drawChamferRect(14, 14, 76, 44, 6, 1, dim);
    c.drawTextCentered(52, 29, "ESC", 2, pri, 1);
    truncUtf8(tBuf, sizeof(tBuf), _title[0] ? _title : "HTML", 11);
    c.drawTextCentered(198, 29, tBuf, 2, pri, 1);
    c.fillChamferRect(298, 14, 98, 44, 6, dark);
    c.drawChamferRect(298, 14, 98, 44, 6, 1, pri);
    c.drawTextCentered(347, 29, "RELOAD", 2, pri, 1);
    c.drawHLine(16, 68, 378, dim);

    c.fillRect(0, kViewportBot, c.width(), c.height() - kViewportBot, 0x0000);
    int maxScroll = maxScrollY();
    if (maxScroll > 0) {
        c.fillChamferRect(18, 444, 120, 44, 6, dark);
        c.drawChamferRect(18, 444, 120, 44, 6, 1, (_scrollY > 0) ? pri : dim);
        c.drawTextCentered(78, 459, "UP", 2, (_scrollY > 0) ? pri : dim, 1);

        // Page index from viewport-sized steps (matches UP/DOWN / swipe paging)
        const int step = pageStep();
        int pages = (_contentHeight + step - 1) / step;
        if (pages < 2) pages = 2; // scrollable ⇒ at least 2 pages in the footer
        int page = (_scrollY / step) + 1;
        if (_scrollY >= maxScroll) page = pages;
        if (page < 1) page = 1;
        if (page > pages) page = pages;
        char posBuf[20];
        snprintf(posBuf, sizeof(posBuf), "%d/%d  %dw", page, pages, _widgetCount);
        c.drawTextCentered(205, 459, posBuf, 2, mid, 1);

        c.fillChamferRect(272, 444, 120, 44, 6, (_scrollY < maxScroll) ? pri : dark);
        c.drawChamferRect(272, 444, 120, 44, 6, 1, pri);
        c.drawTextCentered(332, 459, "DOWN", 2, (_scrollY < maxScroll) ? 0x0000 : dim, 1);
    } else {
        char foot[28];
        snprintf(foot, sizeof(foot), "HTML %d CTRL", _widgetCount);
        c.drawTextCentered(205, 458, foot, 2, dim, 1);
    }

    if (_toastUntilMs != 0 && _toast[0]) {
        c.fillChamferRect(16, 428, 378, 56, 8, pri);
        char tb[40];
        truncUtf8(tb, sizeof(tb), _toast, 22);
        c.drawTextCentered(205, 449, tb, 2, 0x0000, 1);
    }
}

void CgbHtmlControl::renderWidget(Canvas &c, const ColorTheme &theme, const Widget &w, int sy) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);
    const uint16_t faint = Canvas::rgbScaled(theme.primary, 42);

    const bool accent   = (w.flags & F_ACCENT) != 0;
    const bool isCircle = (w.flags & F_CIRCLE) != 0;
    const bool hasColor = (w.flags & F_COLOR) != 0 &&
                          (w.type == WidgetType::BUTTON || w.type == WidgetType::TOGGLE);

    const Rgb8 baseRgb   = hasColor ? rgb565ToRgb8(static_cast<uint16_t>(w.minVal)) : theme.primary;
    const uint16_t wPri  = Canvas::rgb(baseRgb);
    const uint16_t wMid  = Canvas::rgbScaled(baseRgb, 165);
    const uint16_t wDim  = Canvas::rgbScaled(baseRgb, 82);
    const uint16_t wDark = Canvas::rgbScaled(baseRgb, 28);
    const uint16_t wFaint = Canvas::rgbScaled(baseRgb, 48);
    const uint16_t wOnTxt = hasColor ? contrastTextColor(baseRgb) : 0x0000;
    const uint16_t fg = pri;
    const uint16_t brd = accent ? pri : mid;
    const uint16_t wFg = wPri;

    char lbl[32];
    truncUtf8(lbl, sizeof(lbl), w.label[0] ? w.label : "CTRL", (w.w < 220) ? 11 : 18);

    switch (w.type) {
        case WidgetType::BUTTON: {
            if (isCircle) {
                int cx = w.x + w.w / 2;
                int cy = sy + w.h / 2;
                int r  = ((w.w < w.h) ? w.w : w.h) / 2 - 8;
                char cLbl[24];
                truncUtf8(cLbl, sizeof(cLbl), lbl, (r >= 80) ? 11 : 8);
                c.fillCircle(cx, cy, r, wFg);
                c.fillCircle(cx, cy, r - 4, wDark);
                c.drawCircle(cx, cy, r - 9, wDim);
                c.drawTextCentered(cx, cy - 7, cLbl, 2, wFg, 1);
            } else {
                c.fillChamferRect(w.x, sy, w.w, w.h, 8, accent ? wPri : wDark);
                c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, accent ? wPri : brd);
                c.drawTextCentered(w.x + w.w / 2, sy + (w.h / 2) - 7, lbl, 2, accent ? wOnTxt : wFg, 1);
            }
            break;
        }
        case WidgetType::TOGGLE: {
            bool on = (w.value != 0);
            if (isCircle) {
                int cx = w.x + w.w / 2;
                int cy = sy + w.h / 2;
                int r  = ((w.w < w.h) ? w.w : w.h) / 2 - 8;
                char cLbl[24];
                truncUtf8(cLbl, sizeof(cLbl), lbl, (r >= 80) ? 11 : 8);
                int stateScale = (r >= 80) ? 3 : 2;
                if (on) {
                    c.drawCircle(cx, cy, r + 3, wMid);
                    c.fillCircle(cx, cy, r, wPri);
                    c.drawCircle(cx, cy, r - 4, wOnTxt);
                    c.drawTextCentered(cx, cy - 22, cLbl, 2, wOnTxt, 1);
                    c.drawTextCentered(cx, cy + 4, "ON", stateScale, wOnTxt, 1);
                } else {
                    c.fillCircle(cx, cy, r, wFg);
                    c.fillCircle(cx, cy, r - 4, wDark);
                    c.drawCircle(cx, cy, r - 9, wDim);
                    c.drawTextCentered(cx, cy - 22, cLbl, 2, wFg, 1);
                    c.drawTextCentered(cx, cy + 4, "OFF", stateScale, wMid, 1);
                }
            } else {
                c.fillChamferRect(w.x, sy, w.w, w.h, 8, wDark);
                c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, on ? wPri : dim);
                c.drawText(w.x + 16, sy + 24, lbl, 2, wFg, 1);
                c.fillChamferRect(w.x + w.w - 86, sy + 12, 72, 38, 7, on ? wPri : wFaint);
                c.drawChamferRect(w.x + w.w - 86, sy + 12, 72, 38, 7, 1, on ? wPri : wDim);
                c.drawTextCentered(w.x + w.w - 50, sy + 24, on ? "ON" : "OFF", 2, on ? wOnTxt : wMid, 1);
            }
            break;
        }
        case WidgetType::SLIDER: {
            c.fillChamferRect(w.x, sy, w.w, w.h, 8, dark);
            c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, brd);
            c.drawText(w.x + 14, sy + 10, lbl, 2, fg, 1);
            char vBuf[20];
            snprintf(vBuf, sizeof(vBuf), "%d", static_cast<int>(w.value));
            c.drawTextRight(w.x + w.w - 14, sy + 10, vBuf, 2, pri, 1);
            c.fillChamferRect(w.x + 10, sy + 36, 40, 38, 6, faint);
            c.drawTextCentered(w.x + 30, sy + 47, "-", 2, fg, 1);
            c.fillChamferRect(w.x + w.w - 50, sy + 36, 40, 38, 6, faint);
            c.drawTextCentered(w.x + w.w - 30, sy + 47, "+", 2, fg, 1);
            int tx = w.x + 58, ty = sy + 44, tw = w.w - 116, th = 22;
            c.fillChamferRect(tx, ty, tw, th, 5, faint);
            int32_t span = static_cast<int32_t>(w.maxVal) - static_cast<int32_t>(w.minVal);
            int fillW = 0;
            if (span > 0) {
                int32_t clamped = w.value;
                if (clamped < w.minVal) clamped = w.minVal;
                if (clamped > w.maxVal) clamped = w.maxVal;
                fillW = static_cast<int>(((clamped - w.minVal) * (tw - 6)) / span);
            }
            if (fillW > 0) c.fillChamferRect(tx + 3, ty + 3, fillW, th - 6, 3, fg);
            break;
        }
        case WidgetType::VALUE: {
            c.fillChamferRect(w.x, sy, w.w, w.h, 8, dark);
            c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, dim);
            c.fillRect(w.x + 8, sy + 12, 4, w.h - 24, fg);
            c.drawText(w.x + 20, sy + 11, lbl, 1, mid, 1);
            char valStr[36];
            if (w.text[0]) truncUtf8(valStr, sizeof(valStr), w.text, 18);
            else snprintf(valStr, sizeof(valStr), "%d", static_cast<int>(w.value));
            c.drawText(w.x + 20, sy + 32, valStr, 2, fg, 1);
            break;
        }
        case WidgetType::TEXTIN: {
            c.fillChamferRect(w.x, sy, w.w, w.h, 8, dark);
            c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, brd);
            c.drawText(w.x + 14, sy + 10, lbl, 1, mid, 1);
            char tBuf[36];
            if (w.text[0]) truncUtf8(tBuf, sizeof(tBuf), w.text, 18);
            else snprintf(tBuf, sizeof(tBuf), "TAP TO TYPE...");
            c.drawText(w.x + 14, sy + 32, tBuf, 2, w.text[0] ? fg : dim, 1);
            break;
        }
    }
}

void CgbHtmlControl::renderKeyboard(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    c.fillChamferRect(16, 20, 92, 42, 8, cSurface);
    c.drawChamferRect(16, 20, 92, 42, 8, 2, cBorder);
    c.drawTextCentered(62, 34, "BACK", 2, cPrimary, 1);
    c.drawTextCentered(202, 34, "INPUT", 2, cMid, 1);
    c.fillChamferRect(296, 20, 98, 42, 8, cPrimary);
    c.drawTextCentered(345, 34, "SEND", 2, 0x0000, 1);

    c.fillChamferRect(16, 74, 378, 88, 10, cSurface);
    c.drawChamferRect(16, 74, 378, 88, 10, 2, cPrimary);
    const char *vis = (_draftLen > 24) ? (_draft + _draftLen - 24) : _draft;
    char disp[32];
    snprintf(disp, sizeof(disp), "%s_", vis);
    c.drawText(28, 110, disp, 2, cPrimary, 1);

    for (int r = 0; r < 3; ++r) {
        const char *rowStr = kKbRows[_kbPage][r];
        int len = static_cast<int>(strlen(rowStr));
        int ry = 178 + r * 62;
        int kw = (len == 10) ? 36 : 40;
        int gap = 3;
        int totalW = len * kw + (len - 1) * gap;
        int startX = (410 - totalW) / 2;
        for (int col = 0; col < len; ++col) {
            int kx = startX + col * (kw + gap);
            c.fillChamferRect(kx, ry, kw, 54, 6, cSurface);
            c.drawChamferRect(kx, ry, kw, 54, 6, 1, cBorder);
            char ch[2] = {rowStr[col], '\0'};
            c.drawTextCentered(kx + kw / 2, ry + 20, ch, 2, cPrimary, 1);
        }
    }
    static const char *kModeLbl[3] = {"abc", "ABC", "123"};
    c.fillChamferRect(14, 366, 92, 56, 8, Canvas::rgbScaled(theme.primary, 36));
    c.drawTextCentered(60, 386, kModeLbl[_kbPage], 2, cPrimary, 1);
    c.fillChamferRect(112, 366, 116, 56, 8, cSurface);
    c.drawTextCentered(170, 386, "SPACE", 2, cPrimary, 1);
    c.fillChamferRect(234, 366, 82, 56, 8, cSurface);
    c.drawTextCentered(275, 386, "DEL", 2, cPrimary, 1);
    c.fillChamferRect(322, 366, 74, 56, 8, cSurface);
    c.drawTextCentered(359, 386, "CLR", 2, cDim, 1);
}

bool CgbHtmlControl::runParseSelfTest() {
    Serial.println("=== CGB HTML CONTROL PARSE SELF-TEST ===");
    static const char *kFixture =
        "<!doctype html><html><head><meta name=\"cgb-control\" content=\"1\">"
        "<title>LED TEST</title></head><body><!-- cgb-ui -->"
        "<h1>LED TEST</h1>"
        "<form method=\"POST\" action=\"/api/led\">"
        "<input type=\"checkbox\" data-id=\"1\" data-action=\"/api/led\" "
        "data-color=\"#001F\" class=\"circle\" data-label=\"LED\">"
        "<div class=\"value\" data-id=\"2\" data-label=\"STATUS\">OFF</div>"
        "<input type=\"range\" data-id=\"3\" data-label=\"BRT\" min=\"0\" max=\"100\" step=\"5\" value=\"40\" "
        "data-action=\"/api/bri\">"
        "<button data-id=\"4\" data-action=\"/api/ping\" class=\"accent\">PING</button>"
        "<input type=\"button\" data-id=\"5\" value=\"EXTRA1\" data-action=\"/api/e1\">"
        "<input type=\"submit\" data-id=\"6\" value=\"EXTRA2\">"
        "<a class=\"btn\" href=\"/api/e3\">EXTRA3</a>"
        "<button data-id=\"8\" data-action=\"/api/e4\"><span>NEST</span></button>"
        "</form></body></html>";

    CgbHtmlControl ctrl;
    bool ok = ctrl.loadHtml(kFixture, strlen(kFixture), "192.168.4.1");
    Serial.printf("[TEST] loadHtml: %s widgets=%d title='%s' scrollH=%d\n",
                  ok ? "OK" : "FAIL", ctrl.widgetCount(), ctrl.pageTitle(), ctrl.contentHeight());
    bool typesOk = false;
    if (ok && ctrl.widgetCount() >= 8) {
        typesOk =
            ctrl.widgetAt(0).type == WidgetType::TOGGLE &&
            (ctrl.widgetAt(0).flags & F_CIRCLE) != 0 &&
            (ctrl.widgetAt(0).flags & F_COLOR) != 0 &&
            ctrl.widgetAt(1).type == WidgetType::VALUE &&
            ctrl.widgetAt(2).type == WidgetType::SLIDER &&
            ctrl.widgetAt(2).value == 40 &&
            ctrl.widgetAt(3).type == WidgetType::BUTTON &&
            ctrl.widgetAt(4).type == WidgetType::BUTTON && // input type=button
            ctrl.widgetAt(5).type == WidgetType::BUTTON && // input type=submit
            ctrl.widgetAt(6).type == WidgetType::BUTTON && // <a class=btn>
            ctrl.widgetAt(7).type == WidgetType::BUTTON &&
            strcmp(ctrl.widgetAt(7).label, "NEST") == 0;   // nested span stripped
    }
    bool scrollOk = ok && (ctrl.contentHeight() > kViewportH);
    Serial.printf("[TEST] widget map (+input/button/a/nested): %s\n", typesOk ? "OK" : "FAIL");
    Serial.printf("[TEST] scroll needed for full page: %s (contentH=%d)\n",
                  scrollOk ? "OK" : "FAIL", ctrl.contentHeight());

    // Chrome hit zones (header/footer) — regression guard for dead RELOAD/UP/DOWN
    bool chromeOk = false;
    bool pageOk = false;
    if (ok && scrollOk) {
        chromeOk =
            ctrl.chromeAtPoint(347, 29) == Chrome::RELOAD &&
            ctrl.chromeAtPoint(52, 29) == Chrome::ESC &&
            ctrl.chromeAtPoint(78, 460) == Chrome::UP &&
            ctrl.chromeAtPoint(332, 460) == Chrome::DOWN &&
            ctrl.chromeAtPoint(205, 240) == Chrome::NONE;
        const int maxS = ctrl.maxScrollY();
        ctrl.fireChrome(Chrome::DOWN);
        pageOk = (maxS > 0) && (ctrl._scrollY > 0) && (ctrl._scrollY <= maxS);
        ctrl.fireChrome(Chrome::UP);
        pageOk = pageOk && (ctrl._scrollY == 0);
    }
    Serial.printf("[TEST] chrome hit (ESC/RELOAD/UP/DOWN): %s\n", chromeOk ? "OK" : "FAIL");
    Serial.printf("[TEST] page UP/DOWN scroll: %s (scrollY=%d max=%d)\n",
                  pageOk ? "OK" : "FAIL", ctrl._scrollY, ctrl.maxScrollY());
    bool overall = ok && typesOk && scrollOk && chromeOk && pageOk;
    Serial.printf("[TEST] OVERALL: %s\n", overall ? "PASS" : "FAIL");
    Serial.println("=== CGB HTML CONTROL PARSE SELF-TEST DONE ===");
    return overall;
}
