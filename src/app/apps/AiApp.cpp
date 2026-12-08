#include "AiApp.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_wifi.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

static bool hitRect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < (x + w) && py >= y && py < (y + h);
}

static const char *kKbRu[3][11] = {
    {"Й","Ц","У","К","Е","Н","Г","Ш","Щ","З","Х"},
    {"Ф","Ы","В","А","П","Р","О","Л","Д","Ж","Э"},
    {"Я","Ч","С","М","И","Т","Ь","Б","Ю","Ё","Ъ"}
};
static const char *kKbLower[3][11] = {
    {"q","w","e","r","t","y","u","i","o","p","-"},
    {"a","s","d","f","g","h","j","k","l",":",","},
    {"z","x","c","v","b","n","m",".","!","?","/"}
};
static const char *kKbUpper[3][11] = {
    {"Q","W","E","R","T","Y","U","I","O","P","-"},
    {"A","S","D","F","G","H","J","K","L",":",","},
    {"Z","X","C","V","B","N","M",".","!","?","/"}
};
static const char *kKbSym[3][11] = {
    {"1","2","3","4","5","6","7","8","9","0","№"},
    {"+","-","*","/","=","^","(",")","[","]","%"},
    {"×","÷","±","√","π","°","<",">",".",",","_"}
};

static constexpr const char *kGoogleAiHost = "www.google.com";
static constexpr const char *kUa =
    "Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36";

static char *findCi(char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return hay;
    size_t nlen = strlen(needle);
    for (char *p = hay; *p; ++p) {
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

} // namespace

size_t AiApp::utf8CharLen(uint8_t lead) {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

void AiApp::utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str) {
    if (!buf || !utf8Str || cap < 2) return;
    size_t add = strlen(utf8Str);
    if (len + add >= cap) return;
    memcpy(buf + len, utf8Str, add);
    len += add;
    buf[len] = '\0';
}

void AiApp::utf8Del(char *buf, size_t &len) {
    if (!buf || len == 0) return;
    size_t i = len;
    while (i > 0) {
        --i;
        if ((static_cast<uint8_t>(buf[i]) & 0xC0) != 0x80) break;
    }
    buf[i] = '\0';
    len = i;
}

void AiApp::truncUtf8(char *dst, size_t dstCap, const char *src, int maxCp) {
    if (!dst || dstCap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t bi = 0;
    int cps = 0;
    for (size_t i = 0; src[i] && cps < maxCp;) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(src[i]));
        if (bi + cl >= dstCap) break;
        memcpy(dst + bi, src + i, cl);
        bi += cl;
        i += cl;
        ++cps;
    }
    dst[bi] = '\0';
}

void AiApp::urlEncode(const char *in, char *out, size_t outCap) {
    if (!out || outCap == 0) return;
    out[0] = '\0';
    if (!in) return;
    size_t o = 0;
    for (size_t i = 0; in[i]; ++i) {
        unsigned char c = static_cast<unsigned char>(in[i]);
        auto put = [&](char ch) {
            if (o + 1 < outCap) out[o++] = ch;
        };
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            put(static_cast<char>(c));
        } else if (c == ' ') {
            put('+');
        } else {
            if (o + 3 >= outCap) break;
            static const char *hex = "0123456789ABCDEF";
            put('%');
            put(hex[(c >> 4) & 0xF]);
            put(hex[c & 0xF]);
        }
    }
    out[o] = '\0';
}

bool AiApp::extractAttr(const char *html, const char *attr, char *out, size_t outCap) {
    if (!html || !attr || !out || outCap == 0) return false;
    out[0] = '\0';
    char needle[64];
    snprintf(needle, sizeof(needle), "%s=\"", attr);
    const char *p = strstr(html, needle);
    char endCh = '"';
    if (!p) {
        snprintf(needle, sizeof(needle), "%s='", attr);
        p = strstr(html, needle);
        if (!p) return false;
        endCh = '\'';
    }
    p += strlen(needle);
    size_t n = 0;
    while (p[n] && p[n] != endCh && n + 1 < outCap) {
        out[n] = p[n];
        ++n;
    }
    out[n] = '\0';
    return n > 0;
}

void AiApp::stripHtmlToText(const char *html, char *out, size_t outCap) {
    if (!out || outCap == 0) return;
    out[0] = '\0';
    if (!html) return;
    size_t o = 0;
    bool inTag = false;
    bool lastSpace = true;
    auto emit = [&](char ch) {
        if (o + 1 >= outCap) return;
        if (ch == '\r') return;
        if (ch == '\n' || ch == '\t') ch = ' ';
        if (ch == ' ') {
            if (lastSpace) return;
            lastSpace = true;
        } else {
            lastSpace = false;
        }
        out[o++] = ch;
    };
    for (const char *p = html; *p; ++p) {
        if (*p == '<') {
            auto startsTag = [](const char *s, const char *tag) -> bool {
                size_t n = strlen(tag);
                for (size_t i = 0; i < n; ++i) {
                    if (!s[i] || tolower(static_cast<unsigned char>(s[i])) !=
                                     tolower(static_cast<unsigned char>(tag[i]))) {
                        return false;
                    }
                }
                return true;
            };
            if (startsTag(p, "<script") || startsTag(p, "<style")) {
                const bool script = startsTag(p, "<script");
                const char *close = script ? "</script>" : "</style>";
                const char *end = findCi(const_cast<char *>(p), close);
                if (end) {
                    p = end + strlen(close) - 1;
                    continue;
                }
            }
            inTag = true;
            continue;
        }
        if (*p == '>') {
            inTag = false;
            emit(' ');
            continue;
        }
        if (inTag) continue;
        if (*p == '&') {
            if (strncmp(p, "&nbsp;", 6) == 0) { emit(' '); p += 5; continue; }
            if (strncmp(p, "&amp;", 5) == 0) { emit('&'); p += 4; continue; }
            if (strncmp(p, "&lt;", 4) == 0) { emit('<'); p += 3; continue; }
            if (strncmp(p, "&gt;", 4) == 0) { emit('>'); p += 3; continue; }
            if (strncmp(p, "&quot;", 6) == 0) { emit('"'); p += 5; continue; }
            if (p[1] == '#') {
                const char *semi = strchr(p, ';');
                if (semi) { p = semi; continue; }
            }
        }
        emit(*p);
    }
    while (o > 0 && out[o - 1] == ' ') --o;
    out[o] = '\0';
}

void AiApp::refreshWifiStatusOnly() {
    if (WiFi.status() == WL_CONNECTED) {
        IPAddress ip = WiFi.localIP();
        snprintf(_status, sizeof(_status), "WIFI %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    } else {
        snprintf(_status, sizeof(_status), "OPEN WI-FI · 2.4GHz");
    }
}

void AiApp::onEnter() {
    _view = View::MAIN;
    _kbPage = KbPage::RU;
    _scrollY = 0;
    _openWifi = false;
    _dragLastY = -1;
    _dirty = true;
    _answer[0] = '\0';
    _source[0] = '\0';
    // NEVER block here — previous freeze was sync reconnect/HTTPS on UI thread
    cancelJob();
    refreshWifiStatusOnly();
    Serial.printf("[AI] enter wifi=%d\n", WiFi.status() == WL_CONNECTED ? 1 : 0);
}

void AiApp::onExit() {
    _openWifi = false;
    cancelJob();
}

void AiApp::cancelJob() {
    if (!_jobRunning && !_jobTask) {
        _jobCancel = false;
        _jobDone = false;
        return;
    }
    _jobCancel = true;
    // Don't vTaskDelete from UI — worker checks cancel between HTTP stages
    // and self-exits. Mark done so UI can clear busy state quickly if stuck.
    uint32_t start = millis();
    while (_jobRunning && (millis() - start) < 50) {
        // brief yield only — never long-block UI
        delay(1);
    }
    if (_jobRunning) {
        // Worker still in blocking HTTPS — abandon handle; task will exit and clear
        Serial.println("[AI] cancel signaled (worker may finish current GET)");
    }
}

void AiApp::askTaskThunk(void *arg) {
    static_cast<AiApp *>(arg)->askTaskBody();
}

void AiApp::startAskAsync(const char *query) {
    if (!query || !query[0]) {
        snprintf(_status, sizeof(_status), "EMPTY QUERY");
        _dirty = true;
        return;
    }
    if (_jobRunning) {
        snprintf(_status, sizeof(_status), "BUSY...");
        _dirty = true;
        return;
    }
    if (WiFi.status() != WL_CONNECTED) {
        snprintf(_status, sizeof(_status), "OPEN WI-FI · 2.4GHz");
        _dirty = true;
        return;
    }

    strncpy(_jobQuery, query, sizeof(_jobQuery) - 1);
    _jobQuery[sizeof(_jobQuery) - 1] = '\0';
    _jobAnswer[0] = '\0';
    _jobSource[0] = '\0';
    snprintf(_jobStatus, sizeof(_jobStatus), "ASKING...");
    _jobOk = false;
    _jobCancel = false;
    _jobDone = false;
    _jobRunning = true;
    snprintf(_status, sizeof(_status), "ASKING...");
    _dirty = true;

    BaseType_t ok = xTaskCreatePinnedToCore(
        askTaskThunk, "ai_ask", 12288, this, 1, &_jobTask, 0);
    if (ok != pdPASS) {
        _jobRunning = false;
        _jobTask = nullptr;
        snprintf(_status, sizeof(_status), "TASK FAIL");
        _dirty = true;
        Serial.println("[AI] xTaskCreate failed");
    }
}

void AiApp::askTaskBody() {
    auto finish = [&](bool ok) {
        _jobOk = ok;
        _jobDone = true;
        _jobRunning = false;
        _jobTask = nullptr;
        vTaskDelete(nullptr);
    };

    if (_jobCancel) {
        snprintf(_jobStatus, sizeof(_jobStatus), "CANCELLED");
        finish(false);
        return;
    }
    if (WiFi.status() != WL_CONNECTED) {
        snprintf(_jobStatus, sizeof(_jobStatus), "NO WIFI");
        finish(false);
        return;
    }

    WiFi.setSleep(false);
    esp_wifi_set_ps(WIFI_PS_NONE);

    char enc[400];
    urlEncode(_jobQuery, enc, sizeof(enc));
    Serial.printf("[AI] async ask q='%s'\n", _jobQuery);

    const size_t kCap = 40 * 1024;
    char *buf = static_cast<char *>(ps_malloc(kCap));
    if (!buf) buf = static_cast<char *>(malloc(kCap));
    if (!buf) {
        snprintf(_jobStatus, sizeof(_jobStatus), "NO MEM");
        finish(false);
        return;
    }

    bool ok = false;
    if (!_jobCancel) {
        snprintf(_jobStatus, sizeof(_jobStatus), "GOOGLE AI...");
        ok = fetchGoogleAiMode(enc, buf, kCap);
    }
    if (!ok && !_jobCancel) {
        snprintf(_jobStatus, sizeof(_jobStatus), "DDG FALLBACK...");
        ok = fetchDuckDuckGo(enc, buf, kCap);
    }
    free(buf);

    if (_jobCancel) {
        snprintf(_jobStatus, sizeof(_jobStatus), "CANCELLED");
        _jobAnswer[0] = '\0';
        finish(false);
        return;
    }
    if (!ok) {
        if (!_jobStatus[0] || strstr(_jobStatus, "FALLBACK") || strstr(_jobStatus, "GOOGLE")) {
            snprintf(_jobStatus, sizeof(_jobStatus), "NO ANSWER");
        }
        snprintf(_jobAnswer, sizeof(_jobAnswer),
                 "No answer (%s). Use WI-FI app, join phone hotspot on 2.4GHz "
                 "(ESP32 cannot see 5GHz-only hotspots).",
                 _jobStatus);
        strncpy(_jobSource, "STATUS", sizeof(_jobSource) - 1);
    }
    finish(ok);
}

bool AiApp::httpsGet(const char *url, char *bodyOut, size_t bodyCap, size_t *gotOut, int *httpCodeOut) {
    if (gotOut) *gotOut = 0;
    if (httpCodeOut) *httpCodeOut = 0;
    if (!url || !bodyOut || bodyCap < 8) return false;
    bodyOut[0] = '\0';
    if (_jobCancel) return false;

    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(8000);

    HTTPClient http;
    http.setTimeout(9000);
    http.setReuse(false);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http.begin(client, url)) return false;
    http.addHeader("User-Agent", kUa);
    http.addHeader("Accept", "text/html,application/json;q=0.9,*/*;q=0.8");
    http.addHeader("Accept-Language", "ru-RU,ru;q=0.9,en;q=0.7");
    http.addHeader("Connection", "close");

    int code = http.GET();
    if (httpCodeOut) *httpCodeOut = code;
    Serial.printf("[AI] GET %d\n", code);
    if (_jobCancel || code < 200 || code >= 300) {
        http.end();
        return false;
    }

    size_t got = 0;
    WiFiClient *stream = http.getStreamPtr();
    uint32_t start = millis();
    while (http.connected() && got + 1 < bodyCap && (millis() - start) < 10000) {
        if (_jobCancel) break;
        size_t avail = stream->available();
        if (!avail) {
            delay(5);
            if (!stream->connected() && !stream->available()) break;
            continue;
        }
        size_t room = bodyCap - 1 - got;
        size_t n = stream->readBytes(bodyOut + got, (avail < room) ? avail : room);
        got += n;
    }
    bodyOut[got] = '\0';
    http.end();
    if (gotOut) *gotOut = got;
    return !_jobCancel && got > 0;
}

bool AiApp::fetchGoogleAiMode(const char *queryEncoded, char *html, size_t htmlCap) {
    char url[512];
    snprintf(url, sizeof(url),
             "https://%s/search?q=%s&udm=50&aep=11&hl=ru&gl=ru&ntc=1",
             kGoogleAiHost, queryEncoded);

    size_t got = 0;
    int code = 0;
    if (!httpsGet(url, html, htmlCap, &got, &code)) {
        snprintf(_jobStatus, sizeof(_jobStatus), "GOOGLE HTTP %d", code);
        return false;
    }
    if (findCi(html, "captcha") || findCi(html, "unusual traffic") ||
        findCi(html, "consent.google")) {
        snprintf(_jobStatus, sizeof(_jobStatus), "GOOGLE BLOCKED");
        return false;
    }

    char srtst[96] = {}, xsrf[128] = {}, garc[96] = {}, lro[96] = {}, mlros[96] = {};
    char ei[64] = {}, stkp[64] = {}, sca[48] = {};
    extractAttr(html, "data-srtst", srtst, sizeof(srtst));
    extractAttr(html, "data-xsrf-folwr-token", xsrf, sizeof(xsrf));
    extractAttr(html, "data-garc", garc, sizeof(garc));
    extractAttr(html, "data-lro-token", lro, sizeof(lro));
    extractAttr(html, "data-lro-signature", mlros, sizeof(mlros));
    extractAttr(html, "data-ei", ei, sizeof(ei));
    extractAttr(html, "data-stkp", stkp, sizeof(stkp));
    char *p = strstr(html, "sca_esv=");
    if (p) {
        p += 8;
        size_t n = 0;
        while (p[n] && isxdigit(static_cast<unsigned char>(p[n])) && n + 1 < sizeof(sca)) {
            sca[n] = p[n];
            ++n;
        }
        sca[n] = '\0';
    }

    if (!srtst[0]) {
        stripHtmlToText(html, _jobAnswer, sizeof(_jobAnswer));
        if (strlen(_jobAnswer) > 80) {
            strncpy(_jobSource, "GOOGLE HTML", sizeof(_jobSource) - 1);
            snprintf(_jobStatus, sizeof(_jobStatus), "GOOGLE PAGE");
            return true;
        }
        snprintf(_jobStatus, sizeof(_jobStatus), "NO AI TOKEN");
        _jobAnswer[0] = '\0';
        return false;
    }
    if (_jobCancel) return false;

    char folwr[900];
    snprintf(folwr, sizeof(folwr),
             "https://%s/async/folwr?srtst=%s&garc=%s&mlro=%s&mlros=%s&ei=%s&q=%s"
             "&yv=3&aep=11&gl=ru&hl=ru&sca_esv=%s&udm=50&stkp=%s&cs=0"
             "&async=_fmt:adl,_xsrf:%s",
             kGoogleAiHost, srtst, garc, lro, mlros, ei, queryEncoded,
             sca[0] ? sca : "0", stkp[0] ? stkp : "0", xsrf);

    size_t got2 = 0;
    int code2 = 0;
    if (!httpsGet(folwr, html, htmlCap, &got2, &code2)) {
        snprintf(_jobStatus, sizeof(_jobStatus), "FOLWR %d", code2);
        return false;
    }
    char *chunk = findCi(html, "pTRUV");
    if (!chunk) chunk = findCi(html, "n6owBd");
    if (!chunk) chunk = html;
    stripHtmlToText(chunk, _jobAnswer, sizeof(_jobAnswer));
    if (strlen(_jobAnswer) < 24) {
        snprintf(_jobStatus, sizeof(_jobStatus), "EMPTY AI");
        _jobAnswer[0] = '\0';
        return false;
    }
    strncpy(_jobSource, "GOOGLE AI", sizeof(_jobSource) - 1);
    snprintf(_jobStatus, sizeof(_jobStatus), "GOOGLE AI OK");
    return true;
}

bool AiApp::fetchDuckDuckGo(const char *queryEncoded, char *json, size_t jsonCap) {
    char url[320];
    snprintf(url, sizeof(url),
             "https://api.duckduckgo.com/?q=%s&format=json&no_html=1&skip_disambig=1",
             queryEncoded);
    size_t got = 0;
    int code = 0;
    if (!httpsGet(url, json, jsonCap, &got, &code)) return false;

    auto extractJsonString = [&](const char *key, char *dst, size_t dstCap) -> bool {
        dst[0] = '\0';
        char needle[48];
        snprintf(needle, sizeof(needle), "\"%s\":\"", key);
        char *p = strstr(json, needle);
        if (!p) return false;
        p += strlen(needle);
        size_t n = 0;
        while (*p && *p != '"' && n + 1 < dstCap) {
            if (*p == '\\' && p[1]) {
                char esc = p[1];
                dst[n++] = (esc == 'n') ? ' ' : esc;
                p += 2;
                continue;
            }
            dst[n++] = *p++;
        }
        dst[n] = '\0';
        return n > 0;
    };

    char abstract[900] = {}, answer[400] = {}, heading[120] = {};
    extractJsonString("Heading", heading, sizeof(heading));
    extractJsonString("AbstractText", abstract, sizeof(abstract));
    extractJsonString("Answer", answer, sizeof(answer));
    _jobAnswer[0] = '\0';
    if (answer[0]) snprintf(_jobAnswer, sizeof(_jobAnswer), "%s", answer);
    else if (abstract[0]) {
        if (heading[0]) snprintf(_jobAnswer, sizeof(_jobAnswer), "%s: %s", heading, abstract);
        else snprintf(_jobAnswer, sizeof(_jobAnswer), "%s", abstract);
    }
    if (strlen(_jobAnswer) < 8) return false;
    strncpy(_jobSource, "DDG FALLBACK", sizeof(_jobSource) - 1);
    snprintf(_jobStatus, sizeof(_jobStatus), "DDG FALLBACK");
    return true;
}

void AiApp::applyJobResult() {
    strncpy(_answer, _jobAnswer, sizeof(_answer) - 1);
    _answer[sizeof(_answer) - 1] = '\0';
    strncpy(_status, _jobStatus, sizeof(_status) - 1);
    _status[sizeof(_status) - 1] = '\0';
    strncpy(_source, _jobSource, sizeof(_source) - 1);
    _source[sizeof(_source) - 1] = '\0';
    _scrollY = 0;
    _jobDone = false;
    _dirty = true;
    Serial.printf("[AI] job done ok=%d status=%s src=%s\n",
                  _jobOk ? 1 : 0, _status, _source);
}

bool AiApp::update() {
    if (_jobDone) applyJobResult();
    // While worker runs, keep redrawing so "ASKING..." stays visible — never block
    bool d = _dirty || _jobRunning;
    _dirty = false;
    return d;
}

bool AiApp::handleTouch(const TouchEvent &ev) {
    if (_view == View::KEYBOARD) return handleKeyboardTouch(ev);
    return handleMainTouch(ev);
}

bool AiApp::handleMainTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        cancelJob();
        return true;
    }
    if (ev.type == GestureType::SWIPE_UP) {
        _scrollY += 3;
        _dirty = true;
        return false;
    }
    if (ev.type == GestureType::SWIPE_DOWN) {
        _scrollY -= 3;
        if (_scrollY < 0) _scrollY = 0;
        _dirty = true;
        return false;
    }
    if (ev.type == GestureType::DRAG) {
        if (_dragLastY < 0) _dragLastY = ev.startY;
        int dy = ev.y - _dragLastY;
        if (abs(dy) >= 8) {
            _scrollY -= dy / 10;
            if (_scrollY < 0) _scrollY = 0;
            _dragLastY = ev.y;
            _dirty = true;
        }
        return false;
    }
    if (ev.type == GestureType::RELEASE) {
        _dragLastY = -1;
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    if (hitRect(ev.x, ev.y, 10, 10, 90, 52)) {
        cancelJob();
        return true;
    }

    // WIFI — never sync-reconnect here; open WifiApp instead
    if (hitRect(ev.x, ev.y, 300, 10, 100, 52)) {
        cancelJob();
        _openWifi = true;
        snprintf(_status, sizeof(_status), "OPENING WI-FI...");
        _dirty = true;
        Serial.println("[AI] WIFI → navigate WifiApp");
        return false;
    }

    if (hitRect(ev.x, ev.y, 14, 70, 382, 70)) {
        if (_jobRunning) return false;
        memcpy(_draft, _query, sizeof(_draft));
        _draftLen = _queryLen;
        if (_draftLen >= sizeof(_draft)) _draftLen = sizeof(_draft) - 1;
        _kbPage = KbPage::RU;
        _view = View::KEYBOARD;
        _dirty = true;
        return false;
    }

    if (hitRect(ev.x, ev.y, 14, 150, 186, 52)) {
        if (_jobRunning) {
            snprintf(_status, sizeof(_status), "BUSY — WAIT");
            _dirty = true;
            return false;
        }
        startAskAsync(_query);
        return false;
    }

    if (hitRect(ev.x, ev.y, 210, 150, 186, 52)) {
        if (_jobRunning) {
            cancelJob();
            snprintf(_status, sizeof(_status), "CANCEL...");
        } else {
            _answer[0] = '\0';
            _source[0] = '\0';
            _scrollY = 0;
            refreshWifiStatusOnly();
            snprintf(_status, sizeof(_status), "CLEARED");
        }
        _dirty = true;
        return false;
    }

    if (hitRect(ev.x, ev.y, 14, 448, 120, 44)) {
        _scrollY -= 4;
        if (_scrollY < 0) _scrollY = 0;
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 276, 448, 120, 44)) {
        _scrollY += 4;
        _dirty = true;
        return false;
    }
    return false;
}

bool AiApp::handleKeyboardTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        _view = View::MAIN;
        _dirty = true;
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    if (hitRect(ev.x, ev.y, 12, 12, 84, 46)) {
        _view = View::MAIN;
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 298, 12, 100, 46)) {
        memcpy(_query, _draft, sizeof(_query));
        _queryLen = _draftLen;
        _query[sizeof(_query) - 1] = '\0';
        _view = View::MAIN;
        _dirty = true;
        if (_queryLen > 0) startAskAsync(_query);
        return false;
    }

    const char *(*grid)[11] = kKbRu;
    if (_kbPage == KbPage::LOWER) grid = kKbLower;
    else if (_kbPage == KbPage::UPPER) grid = kKbUpper;
    else if (_kbPage == KbPage::SYM) grid = kKbSym;

    for (int r = 0; r < 3; ++r) {
        int ky = 218 + r * 64;
        for (int col = 0; col < 11; ++col) {
            int kx = 8 + col * 36;
            if (hitRect(ev.x, ev.y, kx, ky, 34, 56)) {
                utf8Append(_draft, _draftLen, sizeof(_draft), grid[r][col]);
                _dirty = true;
                return false;
            }
        }
    }
    if (hitRect(ev.x, ev.y, 8, 414, 98, 62)) {
        _kbPage = static_cast<KbPage>((static_cast<uint8_t>(_kbPage) + 1) % 4);
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 112, 414, 186, 62)) {
        utf8Append(_draft, _draftLen, sizeof(_draft), " ");
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 304, 414, 98, 62)) {
        utf8Del(_draft, _draftLen);
        _dirty = true;
        return false;
    }
    return false;
}

void AiApp::render(Canvas &c, const ColorTheme &theme) {
    if (_view == View::KEYBOARD) {
        renderKeyboard(c, theme);
        return;
    }
    renderMain(c, theme);
}

void AiApp::renderMain(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    c.fillChamferRect(14, 14, 76, 44, 6, dark);
    c.drawChamferRect(14, 14, 76, 44, 6, 1, dim);
    c.drawTextCentered(52, 29, "ESC", 2, pri, 1);

    c.drawTextCentered(198, 29, "GOOGLE AI", 2, pri, 1);

    c.fillChamferRect(300, 14, 96, 44, 6, dark);
    c.drawChamferRect(300, 14, 96, 44, 6, 1, pri);
    c.drawTextCentered(348, 29, "WIFI", 2, pri, 1);

    c.fillChamferRect(14, 70, 382, 70, 8, dark);
    c.drawChamferRect(14, 70, 382, 70, 8, 1, pri);
    if (_query[0]) {
        char qline[48];
        truncUtf8(qline, sizeof(qline), _query, 22);
        c.drawText(28, 86, qline, 2, pri, 1);
        c.drawText(28, 112, "TAP TO EDIT", 1, dim, 1);
    } else {
        c.drawText(28, 96, "TAP TO TYPE QUERY", 2, dim, 1);
    }

    c.fillChamferRect(14, 150, 186, 52, 7, _jobRunning ? dark : pri);
    c.drawTextCentered(107, 168, _jobRunning ? "..." : "SEND", 2,
                       _jobRunning ? mid : 0x0000, 1);

    c.fillChamferRect(210, 150, 186, 52, 7, dark);
    c.drawChamferRect(210, 150, 186, 52, 7, 1, dim);
    c.drawTextCentered(303, 168, _jobRunning ? "STOP" : "CLR", 2, mid, 1);

    char st[44];
    truncUtf8(st, sizeof(st), _status, 28);
    c.drawText(18, 214, st, 2, mid, 1);
    if (_source[0]) {
        char src[28];
        snprintf(src, sizeof(src), "SRC %s", _source);
        c.drawText(18, 238, src, 1, dim, 1);
    } else {
        c.drawText(18, 238, "HOTSPOT MUST BE 2.4GHz", 1, dim, 1);
    }

    c.fillChamferRect(14, 258, 382, 180, 8, dark);
    c.drawChamferRect(14, 258, 382, 180, 8, 1, dim);

    static char lines[48][28];
    int lineCount = 0;
    if (_answer[0]) {
        size_t i = 0;
        size_t alen = strlen(_answer);
        while (i < alen && lineCount < 48) {
            size_t bi = 0;
            int cps = 0;
            while (i < alen && cps < 22 && bi + 4 < sizeof(lines[0])) {
                size_t cl = utf8CharLen(static_cast<uint8_t>(_answer[i]));
                if (i + cl > alen) break;
                memcpy(lines[lineCount] + bi, _answer + i, cl);
                bi += cl;
                i += cl;
                ++cps;
            }
            lines[lineCount][bi] = '\0';
            ++lineCount;
        }
    }
    _answerLines = lineCount;
    const int vis = 7;
    int maxScroll = (lineCount > vis) ? (lineCount - vis) : 0;
    if (_scrollY > maxScroll) _scrollY = maxScroll;
    if (_scrollY < 0) _scrollY = 0;
    if (lineCount == 0) {
        c.drawTextCentered(205, 330, _jobRunning ? "WORKING..." : "ANSWER APPEARS HERE", 2, dim, 1);
    } else {
        for (int row = 0; row < vis; ++row) {
            int li = _scrollY + row;
            if (li >= lineCount) break;
            c.drawText(26, 272 + row * 22, lines[li], 2, pri, 1);
        }
    }

    c.fillChamferRect(14, 448, 120, 44, 6, dark);
    c.drawChamferRect(14, 448, 120, 44, 6, 1, dim);
    c.drawTextCentered(74, 463, "UP", 2, pri, 1);

    char pg[20];
    snprintf(pg, sizeof(pg), "%d/%d",
             maxScroll > 0 ? (_scrollY + 1) : 1,
             maxScroll > 0 ? (maxScroll + 1) : 1);
    c.drawTextCentered(205, 463, pg, 2, mid, 1);

    c.fillChamferRect(276, 448, 120, 44, 6, dark);
    c.drawChamferRect(276, 448, 120, 44, 6, 1, pri);
    c.drawTextCentered(336, 463, "DOWN", 2, pri, 1);
}

void AiApp::renderKeyboard(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 160);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 78);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 26);

    c.fillChamferRect(12, 12, 84, 46, 6, dark);
    c.drawChamferRect(12, 12, 84, 46, 6, 1, dim);
    c.drawTextCentered(54, 28, "BACK", 2, pri, 1);
    c.drawTextCentered(198, 28, "QUERY", 2, pri, 1);
    c.fillChamferRect(298, 12, 100, 46, 6, pri);
    c.drawTextCentered(348, 28, "ASK", 2, 0x0000, 1);

    c.fillChamferRect(14, 70, 382, 134, 8, dark);
    c.drawChamferRect(14, 70, 382, 134, 8, 1, pri);

    char lines[4][80] = {};
    int curL = 0, col = 0;
    size_t bi = 0;
    for (size_t i = 0; i < _draftLen;) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(_draft[i]));
        if (i + cl > _draftLen) cl = _draftLen - i;
        if (col >= 28 || bi + cl >= sizeof(lines[0]) - 2) {
            lines[curL][bi] = '\0';
            if (curL < 3) ++curL;
            else {
                memcpy(lines[0], lines[1], sizeof(lines[0]));
                memcpy(lines[1], lines[2], sizeof(lines[0]));
                memcpy(lines[2], lines[3], sizeof(lines[0]));
                lines[3][0] = '\0';
            }
            col = 0; bi = 0;
        }
        memcpy(lines[curL] + bi, _draft + i, cl);
        bi += cl;
        i += cl;
        ++col;
    }
    if (bi + 1 < sizeof(lines[0])) lines[curL][bi++] = '_';
    lines[curL][bi] = '\0';
    for (int l = 0; l <= curL && l < 4; ++l) {
        c.drawText(26, 86 + l * 28, lines[l], 2, pri, 1);
    }

    const char *(*grid)[11] = kKbRu;
    const char *modeLabel = "АБВ";
    if (_kbPage == KbPage::LOWER) { grid = kKbLower; modeLabel = "abc"; }
    else if (_kbPage == KbPage::UPPER) { grid = kKbUpper; modeLabel = "ABC"; }
    else if (_kbPage == KbPage::SYM) { grid = kKbSym; modeLabel = "123"; }

    for (int r = 0; r < 3; ++r) {
        int ky = 218 + r * 64;
        for (int colIdx = 0; colIdx < 11; ++colIdx) {
            int kx = 8 + colIdx * 36;
            c.fillChamferRect(kx, ky, 34, 56, 4, dark);
            c.drawChamferRect(kx, ky, 34, 56, 4, 1, dim);
            c.drawTextCentered(kx + 17, ky + 21, grid[r][colIdx], 2, pri, 1);
        }
    }

    c.fillChamferRect(8, 414, 98, 62, 6, dark);
    c.drawChamferRect(8, 414, 98, 62, 6, 1, pri);
    c.drawTextCentered(57, 438, modeLabel, 2, pri, 1);
    c.fillChamferRect(112, 414, 186, 62, 6, dark);
    c.drawChamferRect(112, 414, 186, 62, 6, 1, dim);
    c.drawTextCentered(205, 438, "SPACE", 2, mid, 1);
    c.fillChamferRect(304, 414, 98, 62, 6, dark);
    c.drawChamferRect(304, 414, 98, 62, 6, 1, pri);
    c.drawTextCentered(353, 438, "DEL", 2, pri, 1);
}

void AiApp::runSelfTest() {
    Serial.println("=== GOOGLE AI APP SELF-TEST (AITEST) ===");
    char enc[128];
    urlEncode("привет мир", enc, sizeof(enc));
    bool encOk = (strstr(enc, "%") != nullptr);
    Serial.printf("[TEST] urlEncode UTF-8: %s\n", encOk ? "OK" : "FAIL");

    const char *sample = "<div>Hello <b>AI</b> &amp; world</div><script>x</script>";
    char text[128];
    stripHtmlToText(sample, text, sizeof(text));
    bool stripOk = strstr(text, "Hello") && strstr(text, "AI") && !strstr(text, "script");
    Serial.printf("[TEST] stripHtml: %s ('%s')\n", stripOk ? "OK" : "FAIL", text);

    // Must NOT block — no live HTTPS / reconnect in AITEST
    bool wasBusy = _jobRunning;
    Serial.printf("[TEST] non-blocking (jobRunning=%d): OK\n", wasBusy ? 1 : 0);
    Serial.printf("[TEST] Wi-Fi connected: %s\n",
                  WiFi.status() == WL_CONNECTED ? "YES" : "NO");
    Serial.println("[TEST] live ask skipped (AITEST never blocks UI)");

    bool overall = encOk && stripOk && !wasBusy;
    Serial.printf("[TEST] OVERALL: %s\n", overall ? "PASS" : "FAIL");
    Serial.println("=== GOOGLE AI APP SELF-TEST DONE ===");
}
