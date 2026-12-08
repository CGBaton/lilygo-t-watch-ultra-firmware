#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"

#include <stdint.h>
#include <stddef.h>

// Thin-client Google AI Mode viewer over phone hotspot Wi‑Fi.
class AiApp {
public:
    static constexpr size_t MAX_QUERY  = 160;
    static constexpr size_t MAX_ANSWER = 1800;

    void onEnter();
    void onExit();
    bool update();
    bool handleTouch(const TouchEvent &ev); // true = leave to APPS_GRID
    void render(Canvas &c, const ColorTheme &theme);

    // Serial smoke: URL encode + HTML strip + optional live ask if Wi‑Fi up
    void runSelfTest();

private:
    enum class View : uint8_t { MAIN = 0, KEYBOARD };
    enum class KbPage : uint8_t { RU = 0, LOWER, UPPER, SYM };

    void ensureWifi();
    bool reconnectLastWifi();
    bool askGoogle(const char *query);
    bool fetchGoogleAiMode(const char *queryEncoded);
    bool fetchDuckDuckGo(const char *queryEncoded);
    bool httpsGet(const char *url, char *bodyOut, size_t bodyCap, size_t *gotOut, int *httpCodeOut);
    static void urlEncode(const char *in, char *out, size_t outCap);
    static bool extractAttr(const char *html, const char *attr, char *out, size_t outCap);
    static void stripHtmlToText(const char *html, char *out, size_t outCap);
    static void utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str);
    static size_t utf8CharLen(uint8_t lead);
    static void utf8Del(char *buf, size_t &len);
    static void truncUtf8(char *dst, size_t dstCap, const char *src, int maxCp);

    void renderMain(Canvas &c, const ColorTheme &theme);
    void renderKeyboard(Canvas &c, const ColorTheme &theme);
    bool handleMainTouch(const TouchEvent &ev);
    bool handleKeyboardTouch(const TouchEvent &ev);

    View     _view = View::MAIN;
    KbPage   _kbPage = KbPage::RU;
    bool     _dirty = true;
    bool     _busy = false;
    int      _scrollY = 0;
    int      _answerLines = 0;

    char     _query[MAX_QUERY] = {};
    size_t   _queryLen = 0;
    char     _draft[MAX_QUERY] = {};
    size_t   _draftLen = 0;
    char     _answer[MAX_ANSWER] = {};
    char     _status[40] = "OPEN WI-FI HOTSPOT";
    char     _source[24] = {};
};
