#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"

#include <stdint.h>
#include <stddef.h>

// Compact CGB SoftAP HTML control page → watch widgets (used by WI-FI app).
// Not a full browser: parses a tiny dialect and maps to EspApp-like widgets.
class CgbHtmlControl {
public:
    static constexpr int MAX_WIDGETS = 24;
    static constexpr size_t MAX_HTML  = 16384;

    // Names avoid Arduino pin-mode macros (INPUT/OUTPUT) and gpio conflicts.
    enum class WidgetType : uint8_t {
        BUTTON = 1,
        TOGGLE = 2,
        SLIDER = 3,
        VALUE  = 4,
        TEXTIN = 5
    };

    static constexpr uint8_t F_NONE   = 0x00;
    static constexpr uint8_t F_HALF   = 0x01;
    static constexpr uint8_t F_ACCENT = 0x02;
    static constexpr uint8_t F_CIRCLE = 0x08;
    static constexpr uint8_t F_COLOR  = 0x10;

    struct Widget {
        uint8_t     id;
        WidgetType  type;
        uint8_t     flags;
        int16_t     minVal;
        int16_t     maxVal;
        int16_t     step;
        int16_t     value;
        char        label[24];
        char        text[32];
        char        action[48];
        char        method[8];
        int16_t     x, y, w, h;
    };

    void reset();
    bool active() const { return _active; }
    bool keyboardOpen() const { return _kbOpen; }
    const char *pageTitle() const { return _title; }
    int widgetCount() const { return _widgetCount; }
    const Widget &widgetAt(int i) const { return _widgets[i]; }

    bool loadHtml(const char *html, size_t len, const char *baseHost = "192.168.4.1",
                  bool looseDetect = true);
    // Returns true and activates control UI on success.
    // On failure: lastError() describes NO PAGE / HTTP code / EMPTY / PARSE.
    bool fetchFromSoftAp(const char *hostIp = "192.168.4.1", bool looseDetect = true);
    void close();

    const char *lastError() const { return _lastError; }
    int lastHttpCode() const { return _lastHttpCode; }
    const char *host() const { return _host; }
    int skippedTags() const { return _skippedTags; }
    int contentHeight() const { return _contentHeight; }

    bool update();
    bool handleTouch(const TouchEvent &ev);
    void render(Canvas &c, const ColorTheme &theme);

    static bool runParseSelfTest();

private:
    bool parseHtml(const char *html, size_t len);
    void rebuildLayout();
    void renderWidget(Canvas &c, const ColorTheme &theme, const Widget &w, int sy);
    void renderKeyboard(Canvas &c, const ColorTheme &theme);
    bool handleControlTouch(const TouchEvent &ev);
    bool handleKeyboardTouch(const TouchEvent &ev);
    void applySliderFromX(Widget &w, int touchX, bool forceSend);
    bool postWidget(Widget &w, bool refreshAfter);
    bool applyResponseBody(const char *body, size_t len);
    bool applyJsonState(const char *json, size_t len);
    void addWidget(WidgetType type, const char *idStr, const char *label,
                   const char *action, const char *method,
                   int16_t minV, int16_t maxV, int16_t step, int16_t value,
                   const char *text, uint8_t flags, uint16_t color565);
    void densityPackButtons();
    void logParsedWidgets() const;
    int  widgetAtPoint(int px, int py) const;
    void fireWidget(Widget &w);
    // Chrome hit zones (header/footer) — must work on TAP and RELEASE after DRAG press-capture
    enum class Chrome : int8_t {
        NONE = 0,
        ESC,
        RELOAD,
        UP,
        DOWN
    };
    Chrome chromeAtPoint(int px, int py) const;
    bool fireChrome(Chrome chrome); // true = leave HTML CTRL (ESC)
    int  pageStep() const;
    int  maxScrollY() const;
    void clearPressState();
    static void stripTagsToText(const char *src, char *dst, size_t dstCap);

    static bool looksLikeCgbControl(const char *html, size_t len, bool looseDetect);
    static uint16_t parseHexColor(const char *s);
    static void copyTrunc(char *dst, size_t cap, const char *src);
    static bool attrEq(const char *tag, size_t tagLen, const char *name, char *out, size_t outCap);
    static bool classHas(const char *cls, const char *token);
    static const char *findTag(const char *p, const char *end, const char *name, size_t *tagLen);
    static const char *tagEnd(const char *tag, size_t tagLen);
    static void innerText(const char *openEnd, const char *closeName, char *out, size_t outCap);

    bool     _active = false;
    bool     _kbOpen = false;
    bool     _dirty  = true;
    char     _title[24] = {};
    char     _host[24]  = "192.168.4.1";
    char     _formAction[48] = {};
    char     _formMethod[8]  = "POST";

    Widget   _widgets[MAX_WIDGETS] = {};
    int      _widgetCount = 0;
    int      _contentHeight = 0;
    int      _scrollY = 0;

    int8_t   _dragSliderIdx = -1;
    int8_t   _heldBtnIdx = -1;
    int8_t   _pressIdx = -1;         // widget under finger-down
    Chrome   _chromePress = Chrome::NONE; // ESC/RELOAD/UP/DOWN under finger-down
    bool     _pressConsumed = false; // scroll/slider took the gesture
    uint32_t _lastSliderTxMs = 0;
    int8_t   _inputIdx = -1;
    uint8_t  _kbPage = 0;
    char     _draft[48] = {};
    size_t   _draftLen = 0;
    int16_t  _dragScrollLastY = -1;

    char     _toast[40] = {};
    uint32_t _toastUntilMs = 0;

    char     _lastError[32] = {};
    int      _lastHttpCode  = 0;
    int      _skippedTags   = 0;
    int      _htmlBytes     = 0;
    bool     _hitWidgetCap  = false;
};
