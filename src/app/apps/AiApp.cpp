#include "AiApp.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stdio.h>
#include <string.h>

namespace {

static portMUX_TYPE g_rxMux = portMUX_INITIALIZER_UNLOCKED;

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

static AiApp *g_ai = nullptr;
static NimBLEServer *g_server = nullptr;
static NimBLECharacteristic *g_tx = nullptr;
static NimBLECharacteristic *g_rx = nullptr;
static NimBLEAdvertising *g_adv = nullptr;

class AiBleServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer *pServer) override {
        (void)pServer;
        if (g_ai) g_ai->onBleConnect(true);
    }
    void onDisconnect(NimBLEServer *pServer) override {
        (void)pServer;
        if (g_ai) g_ai->onBleConnect(false);
        if (g_adv) {
            g_adv->start();
        }
    }
};

class AiBleRxCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic *pCharacteristic) override {
        if (!g_ai || !pCharacteristic) return;
        std::string v = pCharacteristic->getValue();
        if (v.empty()) return;
        g_ai->onBleRx(reinterpret_cast<const uint8_t *>(v.data()), v.size());
    }
};

static AiBleServerCallbacks g_serverCb;
static AiBleRxCallbacks g_rxCb;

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

void AiApp::onBleConnect(bool connected) {
    if (connected) {
        _evtConnect = true;
    } else {
        _evtDisconnect = true;
    }
}

void AiApp::onBleRx(const uint8_t *data, size_t len) {
    if (!data || len == 0) return;
    portENTER_CRITICAL(&g_rxMux);
    size_t room = sizeof(_rxPending) - 1 - _rxPendingLen;
    if (room > 0) {
        size_t n = (len < room) ? len : room;
        memcpy(_rxPending + _rxPendingLen, data, n);
        _rxPendingLen += n;
        _rxPending[_rxPendingLen] = '\0';
        _evtRx = true;
    }
    portEXIT_CRITICAL(&g_rxMux);
}

void AiApp::refreshBtStatus() {
    if (_awaitingAnswer) {
        snprintf(_status, sizeof(_status), "ASKING...");
    } else if (_bleConnected) {
        snprintf(_status, sizeof(_status), "BT OK");
    } else if (_bleReady) {
        snprintf(_status, sizeof(_status), "BT WAIT");
    } else {
        snprintf(_status, sizeof(_status), "BT OFF");
    }
}

void AiApp::startBle() {
    if (_bleReady) {
        refreshBtStatus();
        return;
    }
    g_ai = this;
    NimBLEDevice::init(BLE_ADV_NAME);
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);
    NimBLEDevice::setMTU(247);

    g_server = NimBLEDevice::createServer();
    g_server->setCallbacks(&g_serverCb);

    NimBLEService *svc = g_server->createService(NUS_SERVICE_UUID);

    g_tx = svc->createCharacteristic(
        NUS_TX_UUID,
        NIMBLE_PROPERTY::NOTIFY);
    g_rx = svc->createCharacteristic(
        NUS_RX_UUID,
        NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
    g_rx->setCallbacks(&g_rxCb);

    svc->start();

    g_adv = NimBLEDevice::getAdvertising();
    g_adv->addServiceUUID(NUS_SERVICE_UUID);
    g_adv->setName(BLE_ADV_NAME);
    g_adv->setScanResponse(true);
    g_adv->start();

    _bleReady = true;
    _bleConnected = false;
    refreshBtStatus();
    Serial.printf("[AI] BLE advertise \"%s\" NUS %s\n", BLE_ADV_NAME, NUS_SERVICE_UUID);
}

void AiApp::stopBle() {
    cancelAsk();
    if (!_bleReady) {
        g_ai = nullptr;
        return;
    }
    if (g_adv) {
        g_adv->stop();
    }
    NimBLEDevice::deinit(true);
    g_server = nullptr;
    g_tx = nullptr;
    g_rx = nullptr;
    g_adv = nullptr;
    g_ai = nullptr;
    _bleReady = false;
    _bleConnected = false;
    _rxAccLen = 0;
    _rxPendingLen = 0;
    _evtConnect = false;
    _evtDisconnect = false;
    _evtRx = false;
    refreshBtStatus();
    Serial.println("[AI] BLE stopped");
}

bool AiApp::notifyTx(const char *utf8Line) {
    if (!_bleConnected || !g_tx || !utf8Line) return false;
    size_t len = strlen(utf8Line);
    // Keep under default ATT payload; companion reassembles Q: line if needed
    const size_t kChunk = 160;
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > kChunk) n = kChunk;
        g_tx->setValue(reinterpret_cast<const uint8_t *>(utf8Line + off), n);
        g_tx->notify();
        off += n;
        delay(8); // brief yield between notifies — not UI-blocking long
    }
    return true;
}

void AiApp::onEnter() {
    _view = View::MAIN;
    _kbPage = KbPage::RU;
    _scrollY = 0;
    _dragLastY = -1;
    _dirty = true;
    _answer[0] = '\0';
    _answerLen = 0;
    _source[0] = '\0';
    _awaitingAnswer = false;
    _answerStarted = false;
    _rxAccLen = 0;
    _rxPendingLen = 0;
    _evtConnect = false;
    _evtDisconnect = false;
    _evtRx = false;
    startBle();
    refreshBtStatus();
    Serial.println("[AI] enter BLE thin-client");
}

void AiApp::onExit() {
    stopBle();
}

void AiApp::cancelAsk() {
    _awaitingAnswer = false;
    _answerStarted = false;
    refreshBtStatus();
}

void AiApp::startAskBle(const char *query) {
    if (!query || !query[0]) {
        snprintf(_status, sizeof(_status), "EMPTY QUERY");
        _dirty = true;
        return;
    }
    if (_awaitingAnswer) {
        snprintf(_status, sizeof(_status), "BUSY...");
        _dirty = true;
        return;
    }
    if (!_bleConnected) {
        snprintf(_status, sizeof(_status), "BT WAIT");
        _dirty = true;
        return;
    }

    char line[MAX_QUERY + 8];
    snprintf(line, sizeof(line), "Q:%s\n", query);

    _answer[0] = '\0';
    _answerLen = 0;
    _source[0] = '\0';
    _scrollY = 0;
    _answerStarted = false;
    _awaitingAnswer = true;
    _askStartedMs = millis();
    snprintf(_status, sizeof(_status), "ASKING...");
    _dirty = true;

    if (!notifyTx(line)) {
        _awaitingAnswer = false;
        snprintf(_status, sizeof(_status), "TX FAIL");
        _dirty = true;
        Serial.println("[AI] notify Q failed");
        return;
    }
    Serial.printf("[AI] Q sent len=%u\n", static_cast<unsigned>(strlen(query)));
}

void AiApp::handlePhoneLine(const char *line) {
    if (!line || !line[0]) return;

    if (line[0] == 'A' && line[1] == ':') {
        const char *payload = line + 2;
        if (!_answerStarted) {
            _answer[0] = '\0';
            _answerLen = 0;
            _answerStarted = true;
            _scrollY = 0;
            strncpy(_source, "PHONE AI", sizeof(_source) - 1);
            _source[sizeof(_source) - 1] = '\0';
        }
        size_t add = strlen(payload);
        if (_answerLen + add >= sizeof(_answer)) {
            add = sizeof(_answer) - 1 - _answerLen;
        }
        if (add > 0) {
            memcpy(_answer + _answerLen, payload, add);
            _answerLen += add;
            _answer[_answerLen] = '\0';
        }
        _awaitingAnswer = false;
        refreshBtStatus();
        _dirty = true;
        Serial.printf("[AI] A chunk +%u total=%u\n",
                      static_cast<unsigned>(add),
                      static_cast<unsigned>(_answerLen));
        return;
    }

    if (line[0] == 'E' && line[1] == ':') {
        const char *payload = line + 2;
        snprintf(_answer, sizeof(_answer), "ERR: %s", payload[0] ? payload : "unknown");
        _answerLen = strlen(_answer);
        strncpy(_source, "ERROR", sizeof(_source) - 1);
        _awaitingAnswer = false;
        _answerStarted = true;
        refreshBtStatus();
        _dirty = true;
        Serial.printf("[AI] E: %s\n", payload);
        return;
    }

    Serial.printf("[AI] ignore line: %.40s\n", line);
}

void AiApp::pollIncoming() {
    if (_evtConnect) {
        _evtConnect = false;
        _bleConnected = true;
        refreshBtStatus();
        _dirty = true;
        Serial.println("[AI] BT connected");
    }
    if (_evtDisconnect) {
        _evtDisconnect = false;
        _bleConnected = false;
        _awaitingAnswer = false;
        refreshBtStatus();
        _dirty = true;
        Serial.println("[AI] BT disconnected");
    }
    char localRx[512];
    size_t localLen = 0;
    bool hadRx = false;
    portENTER_CRITICAL(&g_rxMux);
    if (_evtRx) {
        _evtRx = false;
        localLen = _rxPendingLen;
        if (localLen >= sizeof(localRx)) localLen = sizeof(localRx) - 1;
        memcpy(localRx, _rxPending, localLen);
        localRx[localLen] = '\0';
        _rxPendingLen = 0;
        _rxPending[0] = '\0';
        hadRx = true;
    }
    portEXIT_CRITICAL(&g_rxMux);

    if (hadRx && localLen > 0) {
        size_t room = sizeof(_rxAcc) - 1 - _rxAccLen;
        size_t n = (localLen < room) ? localLen : room;
        if (n > 0) {
            memcpy(_rxAcc + _rxAccLen, localRx, n);
            _rxAccLen += n;
            _rxAcc[_rxAccLen] = '\0';
        }

        size_t start = 0;
        for (size_t i = 0; i < _rxAccLen; ++i) {
            if (_rxAcc[i] != '\n') continue;
            _rxAcc[i] = '\0';
            size_t L = i - start;
            if (L > 0 && _rxAcc[start + L - 1] == '\r') {
                _rxAcc[start + L - 1] = '\0';
            }
            handlePhoneLine(_rxAcc + start);
            start = i + 1;
        }
        if (start > 0) {
            size_t left = _rxAccLen - start;
            memmove(_rxAcc, _rxAcc + start, left);
            _rxAccLen = left;
            _rxAcc[_rxAccLen] = '\0';
        }
    }

    // Timeout waiting for answer
    if (_awaitingAnswer && (millis() - _askStartedMs) > 45000) {
        _awaitingAnswer = false;
        snprintf(_answer, sizeof(_answer), "Timeout: phone did not reply. Check companion app.");
        _answerLen = strlen(_answer);
        strncpy(_source, "TIMEOUT", sizeof(_source) - 1);
        refreshBtStatus();
        _dirty = true;
    }
}

bool AiApp::update() {
    pollIncoming();
    bool d = _dirty || _awaitingAnswer;
    _dirty = false;
    return d;
}

bool AiApp::handleTouch(const TouchEvent &ev) {
    if (_view == View::KEYBOARD) return handleKeyboardTouch(ev);
    return handleMainTouch(ev);
}

bool AiApp::handleMainTouch(const TouchEvent &ev) {
    // No tap haptics in this app (battery / UX requirement).
    if (ev.type == GestureType::SWIPE_RIGHT) {
        cancelAsk();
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
        cancelAsk();
        return true;
    }

    // BT status / re-advertise tip (no Wi‑Fi navigation)
    if (hitRect(ev.x, ev.y, 300, 10, 100, 52)) {
        if (!_bleReady) startBle();
        else if (!_bleConnected && g_adv) g_adv->start();
        refreshBtStatus();
        _dirty = true;
        return false;
    }

    if (hitRect(ev.x, ev.y, 14, 70, 382, 70)) {
        if (_awaitingAnswer) return false;
        memcpy(_draft, _query, sizeof(_draft));
        _draftLen = _queryLen;
        if (_draftLen >= sizeof(_draft)) _draftLen = sizeof(_draft) - 1;
        _kbPage = KbPage::RU;
        _view = View::KEYBOARD;
        _dirty = true;
        return false;
    }

    if (hitRect(ev.x, ev.y, 14, 150, 186, 52)) {
        if (_awaitingAnswer) {
            snprintf(_status, sizeof(_status), "BUSY — WAIT");
            _dirty = true;
            return false;
        }
        startAskBle(_query);
        return false;
    }

    if (hitRect(ev.x, ev.y, 210, 150, 186, 52)) {
        if (_awaitingAnswer) {
            cancelAsk();
            snprintf(_status, sizeof(_status), "CANCEL");
        } else {
            _answer[0] = '\0';
            _answerLen = 0;
            _source[0] = '\0';
            _scrollY = 0;
            refreshBtStatus();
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
        if (_queryLen > 0) startAskBle(_query);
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

    c.drawTextCentered(198, 29, "AI BT", 2, pri, 1);

    c.fillChamferRect(300, 14, 96, 44, 6, dark);
    c.drawChamferRect(300, 14, 96, 44, 6, 1, _bleConnected ? pri : dim);
    c.drawTextCentered(348, 29, _bleConnected ? "BT OK" : "BT", 2, pri, 1);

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

    c.fillChamferRect(14, 150, 186, 52, 7, _awaitingAnswer ? dark : pri);
    c.drawTextCentered(107, 168, _awaitingAnswer ? "..." : "SEND", 2,
                       _awaitingAnswer ? mid : 0x0000, 1);

    c.fillChamferRect(210, 150, 186, 52, 7, dark);
    c.drawChamferRect(210, 150, 186, 52, 7, 1, dim);
    c.drawTextCentered(303, 168, _awaitingAnswer ? "STOP" : "CLR", 2, mid, 1);

    char st[44];
    truncUtf8(st, sizeof(st), _status, 28);
    c.drawText(18, 214, st, 2, mid, 1);
    if (_source[0]) {
        char src[28];
        snprintf(src, sizeof(src), "SRC %s", _source);
        c.drawText(18, 238, src, 1, dim, 1);
    } else {
        c.drawText(18, 238, "PHONE APP = INTERNET", 1, dim, 1);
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
        c.drawTextCentered(205, 330,
                           _awaitingAnswer ? "WAITING PHONE..." : "ANSWER APPEARS HERE",
                           2, dim, 1);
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
    Serial.println("=== AI BT APP SELF-TEST (AITEST) ===");
    char buf[32] = {};
    size_t len = 0;
    utf8Append(buf, len, sizeof(buf), "тест");
    bool utfOk = (len > 0);
    Serial.printf("[TEST] utf8Append: %s\n", utfOk ? "OK" : "FAIL");
    Serial.printf("[TEST] BLE ready=%d connected=%d\n",
                  _bleReady ? 1 : 0, _bleConnected ? 1 : 0);
    Serial.printf("[TEST] UUIDs service=%s\n", NUS_SERVICE_UUID);
    Serial.printf("[TEST] TX=%s RX=%s\n", NUS_TX_UUID, NUS_RX_UUID);
    Serial.printf("[TEST] adv name=%s\n", BLE_ADV_NAME);
    Serial.println("[TEST] no Wi-Fi / HTTPS in ask path");
    Serial.printf("[TEST] OVERALL: %s\n", utfOk ? "PASS" : "FAIL");
    Serial.println("=== AI BT APP SELF-TEST DONE ===");
}
