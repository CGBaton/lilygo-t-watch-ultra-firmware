#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdint.h>
#include <stddef.h>

// Thin-client Google AI Mode viewer over phone hotspot Wi‑Fi.
// All network I/O runs on a FreeRTOS worker — UI loop never blocks.
class AiApp {
public:
    static constexpr size_t MAX_QUERY  = 160;
    static constexpr size_t MAX_ANSWER = 1800;

    void onEnter();
    void onExit();
    bool update(); // true if UI should redraw
    bool handleTouch(const TouchEvent &ev); // true = leave to APPS_GRID
    void render(Canvas &c, const ColorTheme &theme);

    // WIFI chrome button: cancel HTTP and ask WatchUI to open WifiApp
    bool wantsOpenWifi() const { return _openWifi; }
    void clearOpenWifi() { _openWifi = false; }
    bool isBusy() const { return _jobRunning; }

    void runSelfTest(); // offline only — never blocks on network

private:
    enum class View : uint8_t { MAIN = 0, KEYBOARD };
    enum class KbPage : uint8_t { RU = 0, LOWER, UPPER, SYM };

    void refreshWifiStatusOnly(); // non-blocking status string
    void startAskAsync(const char *query);
    void cancelJob();
    void applyJobResult();

    static void askTaskThunk(void *arg);
    void askTaskBody();

    bool fetchGoogleAiMode(const char *queryEncoded, char *htmlBuf, size_t htmlCap);
    bool fetchDuckDuckGo(const char *queryEncoded, char *jsonBuf, size_t jsonCap);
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
    bool     _openWifi = false;
    int      _scrollY = 0;
    int      _answerLines = 0;
    int      _dragLastY = -1;

    char     _query[MAX_QUERY] = {};
    size_t   _queryLen = 0;
    char     _draft[MAX_QUERY] = {};
    size_t   _draftLen = 0;
    char     _answer[MAX_ANSWER] = {};
    char     _status[40] = "OPEN WI-FI HOTSPOT";
    char     _source[24] = {};

    // Worker job (UI reads results when _jobDone)
    volatile bool _jobRunning = false;
    volatile bool _jobDone = false;
    volatile bool _jobCancel = false;
    TaskHandle_t  _jobTask = nullptr;
    char     _jobQuery[MAX_QUERY] = {};
    char     _jobAnswer[MAX_ANSWER] = {};
    char     _jobStatus[40] = {};
    char     _jobSource[24] = {};
    bool     _jobOk = false;
};
