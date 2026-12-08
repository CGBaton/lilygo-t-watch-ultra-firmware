#include "AiApp.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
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

// Google AI Mode entry URL (answer streams via /async/folwr after tokens).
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
    if (!p) {
        // try single quotes
        snprintf(needle, sizeof(needle), "%s='", attr);
        p = strstr(html, needle);
        if (!p) return false;
        p += strlen(needle);
        size_t n = 0;
        while (p[n] && p[n] != '\'' && n + 1 < outCap) {
            out[n] = p[n];
            ++n;
        }
        out[n] = '\0';
        return n > 0;
    }
    p += strlen(needle);
    size_t n = 0;
    while (p[n] && p[n] != '"' && n + 1 < outCap) {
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
            // drop script/style blocks (case-insensitive tag match)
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
            // numeric &#...; skip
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

void AiApp::onEnter() {
    _view = View::MAIN;
    _kbPage = KbPage::RU;
    _scrollY = 0;
    _busy = false;
    _dirty = true;
    _answer[0] = '\0';
    _source[0] = '\0';
    ensureWifi();
}

void AiApp::onExit() {
    _busy = false;
}

bool AiApp::update() {
    bool d = _dirty;
    _dirty = false;
    return d;
}

bool AiApp::reconnectLastWifi() {
    Preferences prefs;
    char ssid[33] = {};
    char pass[65] = {};
    if (!prefs.begin("cgb_wifi", true)) return false;
    String s = prefs.getString("ssid", "");
    String p = prefs.getString("pass", "");
    prefs.end();
    if (s.length() == 0) return false;
    strncpy(ssid, s.c_str(), sizeof(ssid) - 1);
    strncpy(pass, p.c_str(), sizeof(pass) - 1);

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.disconnect(false, false);
    delay(80);
    if (pass[0]) WiFi.begin(ssid, pass);
    else WiFi.begin(ssid);

    snprintf(_status, sizeof(_status), "JOIN %s", ssid);
    _dirty = true;
    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) {
        delay(200);
    }
    return WiFi.status() == WL_CONNECTED;
}

void AiApp::ensureWifi() {
    if (WiFi.status() == WL_CONNECTED) {
        IPAddress ip = WiFi.localIP();
        snprintf(_status, sizeof(_status), "WIFI %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        Serial.printf("[AI] Wi-Fi OK ssid=%s ip=%s\n",
                      WiFi.SSID().c_str(), ip.toString().c_str());
        return;
    }
    snprintf(_status, sizeof(_status), "CONNECTING...");
    if (reconnectLastWifi()) {
        IPAddress ip = WiFi.localIP();
        snprintf(_status, sizeof(_status), "WIFI %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        Serial.printf("[AI] Rejoined hotspot ssid=%s\n", WiFi.SSID().c_str());
    } else {
        snprintf(_status, sizeof(_status), "OPEN WI-FI APP");
        Serial.println("[AI] No Wi-Fi — join phone hotspot in WI-FI app");
    }
    _dirty = true;
}

bool AiApp::httpsGet(const char *url, char *bodyOut, size_t bodyCap, size_t *gotOut, int *httpCodeOut) {
    if (gotOut) *gotOut = 0;
    if (httpCodeOut) *httpCodeOut = 0;
    if (!url || !bodyOut || bodyCap < 8) return false;
    bodyOut[0] = '\0';

    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(12000);

    HTTPClient http;
    http.setTimeout(14000);
    http.setReuse(false);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http.begin(client, url)) {
        Serial.println("[AI] HTTP begin fail");
        return false;
    }
    http.addHeader("User-Agent", kUa);
    http.addHeader("Accept", "text/html,application/xhtml+xml,application/json;q=0.9,*/*;q=0.8");
    http.addHeader("Accept-Language", "ru-RU,ru;q=0.9,en-US;q=0.8,en;q=0.7");
    http.addHeader("Connection", "close");

    int code = http.GET();
    if (httpCodeOut) *httpCodeOut = code;
    Serial.printf("[AI] GET %d %s\n", code, url);
    if (code < 200 || code >= 300) {
        http.end();
        return false;
    }

    // Stream into buffer with hard cap (PSRAM preferred)
    size_t got = 0;
    WiFiClient *stream = http.getStreamPtr();
    uint32_t start = millis();
    while (http.connected() && got + 1 < bodyCap && (millis() - start) < 16000) {
        size_t avail = stream->available();
        if (!avail) {
            delay(5);
            if (!stream->connected() && !stream->available()) break;
            continue;
        }
        size_t room = bodyCap - 1 - got;
        size_t n = stream->readBytes(bodyOut + got, (avail < room) ? avail : room);
        got += n;
        if (got + 1 >= bodyCap) break;
    }
    bodyOut[got] = '\0';
    http.end();
    if (gotOut) *gotOut = got;
    Serial.printf("[AI] body %uB\n", static_cast<unsigned>(got));
    return got > 0;
}

bool AiApp::fetchGoogleAiMode(const char *queryEncoded) {
    // Primary: Google AI Mode page (udm=50) then /async/folwr with session tokens.
    char url[512];
    snprintf(url, sizeof(url),
             "https://%s/search?q=%s&udm=50&aep=11&hl=ru&gl=ru&ntc=1",
             kGoogleAiHost, queryEncoded);

    // 48KB body buffer in PSRAM if possible
    const size_t kCap = 48 * 1024;
    char *html = static_cast<char *>(ps_malloc(kCap));
    if (!html) html = static_cast<char *>(malloc(kCap));
    if (!html) {
        snprintf(_status, sizeof(_status), "NO MEM");
        return false;
    }

    size_t got = 0;
    int code = 0;
    bool okPage = httpsGet(url, html, kCap, &got, &code);
    if (!okPage) {
        free(html);
        snprintf(_status, sizeof(_status), "GOOGLE HTTP %d", code);
        return false;
    }

    // Consent / captcha heuristics
    if (findCi(html, "captcha") || findCi(html, "unusual traffic") ||
        findCi(html, "consent.google")) {
        free(html);
        snprintf(_status, sizeof(_status), "GOOGLE BLOCKED");
        Serial.println("[AI] Google challenge/consent page");
        return false;
    }

    char srtst[96] = {}, xsrf[128] = {}, garc[96] = {}, lro[96] = {}, mlros[96] = {};
    char ei[64] = {}, stkp[64] = {}, ved[96] = {}, sca[48] = {};
    extractAttr(html, "data-srtst", srtst, sizeof(srtst));
    extractAttr(html, "data-xsrf-folwr-token", xsrf, sizeof(xsrf));
    extractAttr(html, "data-garc", garc, sizeof(garc));
    extractAttr(html, "data-lro-token", lro, sizeof(lro));
    extractAttr(html, "data-lro-signature", mlros, sizeof(mlros));
    extractAttr(html, "data-ei", ei, sizeof(ei));
    extractAttr(html, "data-stkp", stkp, sizeof(stkp));
    extractAttr(html, "data-ved", ved, sizeof(ved));
    // sca_esv in URL-ish text
    {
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
    }

    Serial.printf("[AI] tokens srtst=%d xsrf=%d garc=%d lro=%d\n",
                  srtst[0] != 0, xsrf[0] != 0, garc[0] != 0, lro[0] != 0);

    if (!srtst[0]) {
        // Sometimes a short overview is already inlined — strip whole page as last resort text
        stripHtmlToText(html, _answer, sizeof(_answer));
        free(html);
        if (strlen(_answer) > 80) {
            strncpy(_source, "GOOGLE HTML", sizeof(_source) - 1);
            snprintf(_status, sizeof(_status), "GOOGLE PAGE");
            return true;
        }
        snprintf(_status, sizeof(_status), "NO AI TOKEN");
        return false;
    }

    // Build folwr URL (token-driven AI answer stream)
    char folwr[900];
    snprintf(folwr, sizeof(folwr),
             "https://%s/async/folwr?srtst=%s&garc=%s&mlro=%s&mlros=%s&ei=%s&q=%s"
             "&yv=3&aep=11&gl=ru&hl=ru&sca_esv=%s&udm=50&stkp=%s&cs=0"
             "&async=_fmt:adl,_xsrf:%s",
             kGoogleAiHost,
             srtst, garc, lro, mlros, ei, queryEncoded,
             sca[0] ? sca : "0", stkp[0] ? stkp : "0", xsrf);

    size_t got2 = 0;
    int code2 = 0;
    bool okFolwr = httpsGet(folwr, html, kCap, &got2, &code2);
    if (!okFolwr) {
        free(html);
        snprintf(_status, sizeof(_status), "FOLWR %d", code2);
        return false;
    }

    // Prefer known AI answer class markers if present; else full strip
    char *chunk = findCi(html, "pTRUV");
    if (!chunk) chunk = findCi(html, "n6owBd");
    if (!chunk) chunk = html;
    stripHtmlToText(chunk, _answer, sizeof(_answer));
    free(html);

    // Trim noisy UI leftovers
    auto stripSuffix = [&](const char *noise) {
        size_t al = strlen(_answer);
        size_t nl = strlen(noise);
        while (al >= nl && strcmp(_answer + al - nl, noise) == 0) {
            al -= nl;
            while (al > 0 && _answer[al - 1] == ' ') --al;
            _answer[al] = '\0';
        }
    };
    stripSuffix("Copy");
    stripSuffix("Share");
    stripSuffix("Good response");
    stripSuffix("Bad response");

    if (strlen(_answer) < 24) {
        snprintf(_status, sizeof(_status), "EMPTY AI");
        _answer[0] = '\0';
        return false;
    }
    strncpy(_source, "GOOGLE AI", sizeof(_source) - 1);
    snprintf(_status, sizeof(_status), "GOOGLE AI OK");
    return true;
}

bool AiApp::fetchDuckDuckGo(const char *queryEncoded) {
    // Practical fallback: Instant Answer JSON (no JS), readable AbstractText.
    char url[320];
    snprintf(url, sizeof(url),
             "https://api.duckduckgo.com/?q=%s&format=json&no_html=1&skip_disambig=1",
             queryEncoded);

    const size_t kCap = 16 * 1024;
    char *json = static_cast<char *>(ps_malloc(kCap));
    if (!json) json = static_cast<char *>(malloc(kCap));
    if (!json) return false;

    size_t got = 0;
    int code = 0;
    bool ok = httpsGet(url, json, kCap, &got, &code);
    if (!ok) {
        free(json);
        return false;
    }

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
                // simple unescape
                char esc = p[1];
                if (esc == 'n') dst[n++] = '\n';
                else if (esc == 't') dst[n++] = ' ';
                else dst[n++] = esc;
                p += 2;
                continue;
            }
            dst[n++] = *p++;
        }
        dst[n] = '\0';
        return n > 0;
    };

    char abstract[900] = {};
    char answer[400] = {};
    char heading[120] = {};
    extractJsonString("Heading", heading, sizeof(heading));
    extractJsonString("AbstractText", abstract, sizeof(abstract));
    extractJsonString("Answer", answer, sizeof(answer));

    free(json);

    _answer[0] = '\0';
    if (answer[0]) {
        snprintf(_answer, sizeof(_answer), "%s", answer);
    } else if (abstract[0]) {
        if (heading[0]) snprintf(_answer, sizeof(_answer), "%s: %s", heading, abstract);
        else snprintf(_answer, sizeof(_answer), "%s", abstract);
    }
    if (strlen(_answer) < 8) return false;

    strncpy(_source, "DDG FALLBACK", sizeof(_source) - 1);
    snprintf(_status, sizeof(_status), "DDG FALLBACK");
    return true;
}

bool AiApp::askGoogle(const char *query) {
    if (!query || !query[0]) {
        snprintf(_status, sizeof(_status), "EMPTY QUERY");
        return false;
    }
    if (WiFi.status() != WL_CONNECTED) {
        ensureWifi();
        if (WiFi.status() != WL_CONNECTED) {
            snprintf(_status, sizeof(_status), "NO WIFI");
            return false;
        }
    }

    char enc[400];
    urlEncode(query, enc, sizeof(enc));
    _answer[0] = '\0';
    _source[0] = '\0';
    _scrollY = 0;
    snprintf(_status, sizeof(_status), "ASKING GOOGLE...");
    _dirty = true;

    Serial.printf("[AI] ask q='%s'\n", query);
    Serial.printf("[AI] URL https://%s/search?q=...&udm=50&aep=11&hl=ru&gl=ru\n", kGoogleAiHost);

    if (fetchGoogleAiMode(enc)) {
        _dirty = true;
        return true;
    }

    snprintf(_status, sizeof(_status), "TRY FALLBACK...");
    _dirty = true;
    if (fetchDuckDuckGo(enc)) {
        _dirty = true;
        return true;
    }

    if (!_status[0] || strcmp(_status, "TRY FALLBACK...") == 0) {
        snprintf(_status, sizeof(_status), "NO ANSWER");
    }
    snprintf(_answer, sizeof(_answer),
             "Google AI Mode unavailable on this link (%s). "
             "Join phone hotspot in WI-FI, retry. "
             "VPN stays on the phone — watch is a thin client only.",
             _status);
    strncpy(_source, "STATUS", sizeof(_source) - 1);
    _dirty = true;
    return false;
}

bool AiApp::handleTouch(const TouchEvent &ev) {
    if (_busy) return false;
    if (_view == View::KEYBOARD) return handleKeyboardTouch(ev);
    return handleMainTouch(ev);
}

bool AiApp::handleMainTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) return true; // exit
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
        int dy = ev.y - ev.startY;
        if (abs(dy) >= 10 && abs(dy) > abs(ev.x - ev.startX)) {
            // continuous feel via start-relative steps is coarse; use last-delta style
            static int lastY = -1;
            int prev = (lastY >= 0) ? lastY : ev.startY;
            _scrollY -= (ev.y - prev) / 12;
            if (_scrollY < 0) _scrollY = 0;
            lastY = ev.y;
            _dirty = true;
        }
        return false;
    }
    if (ev.type == GestureType::RELEASE) {
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    // ESC
    if (hitRect(ev.x, ev.y, 10, 10, 90, 52)) return true;

    // RETRY WIFI
    if (hitRect(ev.x, ev.y, 300, 10, 100, 52)) {
        ensureWifi();
        _dirty = true;
        return false;
    }

    // Query field → keyboard
    if (hitRect(ev.x, ev.y, 14, 70, 382, 70)) {
        memcpy(_draft, _query, sizeof(_draft));
        _draftLen = _queryLen;
        if (_draftLen >= sizeof(_draft)) _draftLen = sizeof(_draft) - 1;
        _kbPage = KbPage::RU;
        _view = View::KEYBOARD;
        _dirty = true;
        return false;
    }

    // SEND
    if (hitRect(ev.x, ev.y, 14, 150, 186, 52)) {
        if (_queryLen == 0) {
            snprintf(_status, sizeof(_status), "TYPE QUERY");
            _dirty = true;
            return false;
        }
        _busy = true;
        snprintf(_status, sizeof(_status), "ASKING...");
        _dirty = true;
        askGoogle(_query);
        _busy = false;
        _dirty = true;
        return false;
    }

    // CLR answer
    if (hitRect(ev.x, ev.y, 210, 150, 186, 52)) {
        _answer[0] = '\0';
        _source[0] = '\0';
        _scrollY = 0;
        snprintf(_status, sizeof(_status), "CLEARED");
        _dirty = true;
        return false;
    }

    // Footer scroll buttons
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

    // BACK
    if (hitRect(ev.x, ev.y, 12, 12, 84, 46)) {
        _view = View::MAIN;
        _dirty = true;
        return false;
    }
    // ASK from keyboard
    if (hitRect(ev.x, ev.y, 298, 12, 100, 46)) {
        memcpy(_query, _draft, sizeof(_query));
        _queryLen = _draftLen;
        _query[sizeof(_query) - 1] = '\0';
        _view = View::MAIN;
        _dirty = true;
        if (_queryLen > 0) {
            _busy = true;
            askGoogle(_query);
            _busy = false;
            _dirty = true;
        }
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

    // Query box
    c.fillChamferRect(14, 70, 382, 70, 8, dark);
    c.drawChamferRect(14, 70, 382, 70, 8, 1, pri);
    if (_query[0]) {
        char qline[48];
        truncUtf8(qline, sizeof(qline), _query, 22);
        c.drawText(28, 86, qline, 2, pri, 1);
        if (_queryLen > 40) {
            truncUtf8(qline, sizeof(qline), _query + 40, 22);
            // show more of query poorly — just second truncation from start mid
        }
        c.drawText(28, 112, "TAP TO EDIT", 1, dim, 1);
    } else {
        c.drawText(28, 96, "TAP TO TYPE QUERY", 2, dim, 1);
    }

    c.fillChamferRect(14, 150, 186, 52, 7, pri);
    c.drawTextCentered(107, 168, _busy ? "..." : "SEND", 2, 0x0000, 1);

    c.fillChamferRect(210, 150, 186, 52, 7, dark);
    c.drawChamferRect(210, 150, 186, 52, 7, 1, dim);
    c.drawTextCentered(303, 168, "CLR", 2, mid, 1);

    // Status / source
    char st[44];
    truncUtf8(st, sizeof(st), _status, 28);
    c.drawText(18, 214, st, 2, mid, 1);
    if (_source[0]) {
        char src[28];
        snprintf(src, sizeof(src), "SRC %s", _source);
        c.drawText(18, 238, src, 1, dim, 1);
    }

    // Answer viewport
    c.fillChamferRect(14, 258, 382, 180, 8, dark);
    c.drawChamferRect(14, 258, 382, 180, 8, 1, dim);

    // Wrap answer into ~22-col lines
    static char lines[48][28];
    int lineCount = 0;
    if (_answer[0]) {
        size_t i = 0;
        while (_answer[i] && lineCount < 48) {
            size_t bi = 0;
            int cps = 0;
            while (_answer[i] && cps < 22 && bi + 4 < sizeof(lines[0])) {
                size_t cl = utf8CharLen(static_cast<uint8_t>(_answer[i]));
                if (i + cl > strlen(_answer)) break;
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
        c.drawTextCentered(205, 330, "ANSWER APPEARS HERE", 2, dim, 1);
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
    bool encOk = (strstr(enc, "%") != nullptr) || (strstr(enc, "+") != nullptr);
    Serial.printf("[TEST] urlEncode UTF-8: %s -> %s\n", encOk ? "OK" : "FAIL", enc);

    const char *sample = "<div class=\"pTRUV\">Hello <b>AI</b> &amp; world</div><script>x</script>";
    char text[128];
    stripHtmlToText(sample, text, sizeof(text));
    bool stripOk = (strstr(text, "Hello") && strstr(text, "AI") && strstr(text, "&") && !strstr(text, "script"));
    Serial.printf("[TEST] stripHtml: %s ('%s')\n", stripOk ? "OK" : "FAIL", text);

    bool wifi = (WiFi.status() == WL_CONNECTED);
    Serial.printf("[TEST] Wi-Fi connected: %s\n", wifi ? "YES" : "NO");
    bool liveOk = true;
    if (wifi) {
        Serial.println("[TEST] Live ask (short)...");
        liveOk = askGoogle("2+2");
        Serial.printf("[TEST] live ask: %s status=%s src=%s ansLen=%u\n",
                      liveOk ? "OK" : "FAIL/SOFT",
                      _status, _source, static_cast<unsigned>(strlen(_answer)));
        if (_answer[0]) {
            char preview[80];
            truncUtf8(preview, sizeof(preview), _answer, 60);
            Serial.printf("[TEST] answer preview: %s\n", preview);
        }
    } else {
        Serial.println("[TEST] Skip live ask (no Wi-Fi) — join phone hotspot first");
    }

    bool overall = encOk && stripOk;
    Serial.printf("[TEST] OVERALL: %s\n", overall ? "PASS" : "FAIL");
    Serial.println("=== GOOGLE AI APP SELF-TEST DONE ===");
    (void)liveOk;
}
