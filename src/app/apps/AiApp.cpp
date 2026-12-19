#include "AiApp.h"
#include "../../hw/SdManager.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {

static portMUX_TYPE g_rxMux = portMUX_INITIALIZER_UNLOCKED;

static bool hitRect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < (x + w) && py >= y && py < (y + h);
}

// Standard 11-col ЙЦУКЕН (Х after З — not shifted onto SYM).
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

// Larger hit targets for classroom typing.
static constexpr int kKbCols   = 11;
static constexpr int kKbKeyW   = 37;
static constexpr int kKbKeyH   = 58;
static constexpr int kKbPitchX = 37;
static constexpr int kKbPitchY = 62;
static constexpr int kKbOriginX = 2;
static constexpr int kKbOriginY = 208;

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
        if (g_ai) {
            g_ai->onBleConnect(false);
            // Re-advertise only while the AI app session is open and the screen is awake.
            if (g_adv && g_ai->allowAdvertise()) {
                g_adv->start();
            }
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

size_t AiApp::utf8SafeCopyLen(const char *s, size_t maxBytes) {
    if (!s || maxBytes == 0) return 0;
    size_t i = 0;
    while (s[i] && i < maxBytes) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(s[i]));
        if (i + cl > maxBytes) break;
        // Incomplete sequence at end of available bytes
        for (size_t k = 1; k < cl; ++k) {
            if (!s[i + k]) return i;
        }
        i += cl;
    }
    return i;
}

const char *AiApp::stripBom(const char *s) {
    if (!s) return s;
    const auto *u = reinterpret_cast<const uint8_t *>(s);
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) return s + 3;
    return s;
}

void AiApp::utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str) {
    if (!buf || !utf8Str || cap < 2) return;
    size_t room = cap - 1 - len;
    size_t add = utf8SafeCopyLen(utf8Str, room);
    if (add == 0) return;
    memcpy(buf + len, utf8Str, add);
    len += add;
    buf[len] = '\0';
}

void AiApp::appendAnswerUtf8(const char *payload) {
    payload = stripBom(payload);
    if (!payload || !payload[0]) return;
    // Skip combining marks / normalize a few Wikipedia typography chars into ASCII/Cyrillic-safe form
    char tmp[512];
    size_t tlen = 0;
    const char *p = payload;
    while (*p && tlen + 4 < sizeof(tmp)) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
        uint32_t cp = 0;
        if (cl == 1) {
            cp = static_cast<uint8_t>(*p);
        } else if (cl == 2 && p[1]) {
            cp = ((static_cast<uint8_t>(p[0]) & 0x1Fu) << 6) | (static_cast<uint8_t>(p[1]) & 0x3Fu);
        } else if (cl == 3 && p[1] && p[2]) {
            cp = ((static_cast<uint8_t>(p[0]) & 0x0Fu) << 12) |
                 ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(p[2]) & 0x3Fu);
        } else if (cl == 4 && p[1] && p[2] && p[3]) {
            cp = ((static_cast<uint8_t>(p[0]) & 0x07u) << 18) |
                 ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(p[2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(p[3]) & 0x3Fu);
        } else {
            break; // incomplete — stop; next BLE chunk continues the line assembler
        }
        p += cl;

        // Combining diacritics (Wikipedia: фотоси́нтез) — skip
        if (cp >= 0x0300 && cp <= 0x036F) continue;
        // Typographic punctuation → ASCII
        if (cp == 0x2013 || cp == 0x2014) { tmp[tlen++] = '-'; continue; }
        if (cp == 0x2018 || cp == 0x2019 || cp == 0x201A) { tmp[tlen++] = '\''; continue; }
        if (cp == 0x201C || cp == 0x201D || cp == 0x201E) { tmp[tlen++] = '"'; continue; }
        if (cp == 0x00A0 || cp == 0x202F) { tmp[tlen++] = ' '; continue; }
        if (cp == 0x2026) { // …
            if (tlen + 3 < sizeof(tmp)) { tmp[tlen++] = '.'; tmp[tlen++] = '.'; tmp[tlen++] = '.'; }
            continue;
        }

        // Re-encode codepoint as UTF-8 into tmp (or ASCII for remaps)
        if (cp < 0x80) {
            tmp[tlen++] = static_cast<char>(cp);
        } else if (cp < 0x800) {
            if (tlen + 2 >= sizeof(tmp)) break;
            tmp[tlen++] = static_cast<char>(0xC0 | (cp >> 6));
            tmp[tlen++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            if (tlen + 3 >= sizeof(tmp)) break;
            tmp[tlen++] = static_cast<char>(0xE0 | (cp >> 12));
            tmp[tlen++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            tmp[tlen++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            // Skip astral planes (emoji) — watch font has no glyphs
            continue;
        }
    }
    tmp[tlen] = '\0';
    utf8Append(_answer, _answerLen, sizeof(_answer), tmp);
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

void AiApp::resumeBleIfAllowed() {
    if (_aiSession && !_displayAsleep) startBle();
}

void AiApp::startBle() {
    if (!_aiSession) {
        Serial.println("[AI] startBle skipped — AI app not open");
        return;
    }
    if (!_bleWaitAllowed) {
        Serial.println("[AI] startBle skipped — BLE WAIT OFF in PROCESSES");
        return;
    }
    g_ai = this;
    // Soft re-enter: stack left alive after exit (deinit on UI caused lag/reboot).
    if (_bleReady && g_server && g_tx && g_rx) {
        _bleConnected = (g_server->getConnectedCount() > 0);
        if (g_adv && !_bleConnected) {
            g_adv->start();
        }
        refreshBtStatus();
        Serial.printf("[AI] BLE resume connected=%d\n", _bleConnected ? 1 : 0);
        return;
    }

    if (!NimBLEDevice::getInitialized()) {
        NimBLEDevice::init(BLE_ADV_NAME);
        // Moderate TX — P9 was max power and burns idle battery while advertising
        NimBLEDevice::setPower(ESP_PWR_LVL_P3);
        NimBLEDevice::setMTU(247);
    } else {
        NimBLEDevice::setPower(ESP_PWR_LVL_P3);
    }

    if (!g_server) {
        g_server = NimBLEDevice::createServer();
        g_server->setCallbacks(&g_serverCb);
    }

    NimBLEService *svc = g_server->getServiceByUUID(NUS_SERVICE_UUID);
    if (!svc) {
        svc = g_server->createService(NUS_SERVICE_UUID);
        // READ|NOTIFY so Android can discover CCCD reliably; phone subscribes for Q:
        g_tx = svc->createCharacteristic(
            NUS_TX_UUID,
            NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
        g_rx = svc->createCharacteristic(
            NUS_RX_UUID,
            NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
        g_rx->setCallbacks(&g_rxCb);
        svc->start();
    } else {
        g_tx = svc->getCharacteristic(NUS_TX_UUID);
        g_rx = svc->getCharacteristic(NUS_RX_UUID);
        if (g_rx) g_rx->setCallbacks(&g_rxCb);
    }

    g_adv = NimBLEDevice::getAdvertising();
    g_adv->addServiceUUID(NUS_SERVICE_UUID);
    g_adv->setName(BLE_ADV_NAME);
    g_adv->setScanResponse(true);
    g_adv->start();

    _bleReady = true;
    _bleConnected = (g_server && g_server->getConnectedCount() > 0);
    refreshBtStatus();
    Serial.printf("[AI] BLE advertise \"%s\" NUS %s\n", BLE_ADV_NAME, NUS_SERVICE_UUID);
}

void AiApp::stopBle() {
    // Soft stop peers + advertising. NEVER NimBLEDevice::deinit() here (reboot/lag).
    cancelAsk();
    g_ai = nullptr; // callbacks become no-ops until startBle reattaches
    _bleConnected = false;
    _awaitingAnswer = false;
    _rxAccLen = 0;
    _rxPendingLen = 0;
    _evtConnect = false;
    _evtDisconnect = false;
    _evtRx = false;

    if (g_adv) {
        g_adv->stop();
    }
    if (g_server) {
        std::vector<uint16_t> peers = g_server->getPeerDevices();
        for (uint16_t peer : peers) {
            g_server->disconnect(peer);
        }
    }
    refreshBtStatus();
    Serial.println("[AI] BLE soft-stop (stack kept)");
}

void AiApp::userDisconnect() {
    // Explicit OFF from AI UI — drop phone link, then advertise again for APK reconnect.
    Serial.println("[AI] user disconnect");
    stopBle();
    startBle();
    snprintf(_status, sizeof(_status), "BT WAIT");
    _dirty = true;
}

bool AiApp::notifyTx(const char *utf8Line) {
    if (!_bleConnected || !g_tx || !utf8Line) return false;
    if (g_tx->getSubscribedCount() == 0) {
        Serial.println("[AI] TX notify: no CCCD subscriber");
        return false;
    }
    size_t len = strlen(utf8Line);
    // Small chunks; never split mid-UTF-8; companion reassembles until \n
    const size_t kChunk = 80;
    size_t off = 0;
    while (off < len) {
        size_t n = utf8SafeCopyLen(utf8Line + off, (len - off < kChunk) ? (len - off) : kChunk);
        if (n == 0) break;
        g_tx->setValue(reinterpret_cast<const uint8_t *>(utf8Line + off), n);
        g_tx->notify();
        off += n;
        delay(12);
    }
    return true;
}

void AiApp::onEnter(HardwareManager &hw) {
    _view = View::MAIN;
    _kbPage = KbPage::RU;
    _scrollY = 0;
    _dragLastY = -1;
    _dirty = true;
    _displayAsleep = false;
    _aiSession = true;
    // Free shared SPI SD before BLE (Notes SoftAP / SD can share the bus).
    SdManager::instance().releaseForRadio(hw);
    delay(20);
    yield();
    startBle();
    refreshBtStatus();
    Serial.printf("[AI] enter BLE thin-client connected=%d ready=%d\n",
                  _bleConnected ? 1 : 0, _bleReady ? 1 : 0);
}

void AiApp::onExit() {
    // Leaving AI must drop advertise + GATT so the phone cannot keep the watch awake.
    _view = View::MAIN;
    _dragLastY = -1;
    _aiSession = false;
    _resumeBleOnWake = false;
    Serial.printf("[AI] leave UI → BLE soft-stop connected=%d\n", _bleConnected ? 1 : 0);
    if (_bleReady) stopBle();
}

void AiApp::stopAllRadios() {
    // Notes SoftAP / Chat ESP-NOW need BLE soft-stopped first.
    if (_bleReady) stopBle();
}

void AiApp::onDisplaySleep() {
    // Button off + auto-timeout: radios must go fully quiet.
    _displayAsleep = true;
    _resumeBleOnWake = _aiSession && _bleReady;
    if (!_bleReady) {
        Serial.println("[AI] display sleep: BLE already off");
        return;
    }
    Serial.println("[AI] display sleep: soft-stop BLE (radio off until wake)");
    stopBle();
    _displayAsleep = true; // keep sleep latch (stopBle only touches BLE flags)
}

void AiApp::onDisplayWake() {
    _displayAsleep = false;
    if (!_resumeBleOnWake || !_aiSession) {
        _resumeBleOnWake = false;
        Serial.println("[AI] display wake: no AI session — BLE stays off");
        return;
    }
    // User was in AI: re-advertise so the phone APK auto-reconnects (no manual tap).
    Serial.println("[AI] display wake: restore BLE advertise for APK reconnect");
    if (NimBLEDevice::getInitialized()) {
        NimBLEDevice::setPower(ESP_PWR_LVL_P3);
    }
    startBle();
    refreshBtStatus();
    _dirty = true;
    Serial.printf("[AI] display wake: bleReady=%d connected=%d\n",
                  _bleReady ? 1 : 0, _bleConnected ? 1 : 0);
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
        // Replace in-flight ask so back-to-back questions work without reconnect.
        Serial.println("[AI] replace in-flight ask with new Q");
        _awaitingAnswer = false;
        _answerStarted = false;
        _answer[0] = '\0';
        _answerLen = 0;
    }
    if (!_bleConnected) {
        snprintf(_status, sizeof(_status), "BT WAIT");
        // Keep prior answer; do not fake an instant "no reply".
        _dirty = true;
        return;
    }

    // After sleep/wake the phone may be GATT-connected before CCCD subscribe.
    // Wait briefly for notify subscribers instead of failing instantly.
    if (g_tx && g_tx->getSubscribedCount() == 0) {
        snprintf(_status, sizeof(_status), "ЖДУ ТЕЛЕФОН...");
        _dirty = true;
        const uint32_t waitStart = millis();
        while (g_tx && g_tx->getSubscribedCount() == 0 &&
               static_cast<int32_t>(millis() - waitStart) < 3500) {
            delay(50);
            yield();
            if (g_server) {
                _bleConnected = (g_server->getConnectedCount() > 0);
            }
            if (!_bleConnected) break;
        }
        if (!_bleConnected) {
            snprintf(_status, sizeof(_status), "BT WAIT");
            _dirty = true;
            return;
        }
        if (g_tx && g_tx->getSubscribedCount() == 0) {
            snprintf(_status, sizeof(_status), "PHONE: NO NOTIFY");
            snprintf(_answer, sizeof(_answer),
                     "Телефон подключён, но не подписан. Откройте CGB AI и подождите BT OK.");
            _answerLen = strlen(_answer);
            _answerStarted = true;
            strncpy(_source, "BLE", sizeof(_source) - 1);
            _dirty = true;
            Serial.println("[AI] ask aborted: no CCCD subscriber after wait");
            return;
        }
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
        // Keep awaiting briefly — one soft retry after short settle (reconnect race).
        delay(120);
        yield();
        if (!notifyTx(line)) {
            _awaitingAnswer = false;
            if (g_tx && g_tx->getSubscribedCount() == 0) {
                snprintf(_status, sizeof(_status), "PHONE: NO NOTIFY");
                snprintf(_answer, sizeof(_answer),
                         "Не удалось отправить вопрос. Проверьте приложение CGB AI.");
            } else {
                snprintf(_status, sizeof(_status), "TX FAIL");
                snprintf(_answer, sizeof(_answer),
                         "Сбой BLE при отправке. Повторите через секунду.");
            }
            _answerLen = strlen(_answer);
            _answerStarted = true;
            strncpy(_source, "BLE", sizeof(_source) - 1);
            _dirty = true;
            Serial.println("[AI] notify Q failed after retry");
            return;
        }
    }
    Serial.printf("[AI] Q sent len=%u\n", static_cast<unsigned>(strlen(query)));
}

void AiApp::handlePhoneLine(const char *line) {
    if (!line || !line[0]) return;

    if (line[0] == 'A' && line[1] == ':') {
        const char *payload = stripBom(line + 2);
        if (!_answerStarted) {
            _answer[0] = '\0';
            _answerLen = 0;
            _answerStarted = true;
            _scrollY = 0;
            strncpy(_source, "PHONE AI", sizeof(_source) - 1);
            _source[sizeof(_source) - 1] = '\0';
        }
        size_t before = _answerLen;
        appendAnswerUtf8(payload);
        _awaitingAnswer = false;
        refreshBtStatus();
        _dirty = true;
        Serial.printf("[AI] A chunk +%u total=%u\n",
                      static_cast<unsigned>(_answerLen - before),
                      static_cast<unsigned>(_answerLen));
        return;
    }

    if (line[0] == 'E' && line[1] == ':') {
        const char *payload = stripBom(line + 2);
        _answer[0] = '\0';
        _answerLen = 0;
        // Clear RU error for the watch UI (was "ERR: модель не ответила…" looking instant).
        utf8Append(_answer, _answerLen, sizeof(_answer), "ИИ: ");
        appendAnswerUtf8(payload[0] ? payload : "нет ответа");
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
    char localRx[768];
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
        size_t room = RX_ACC_CAP - 1 - _rxAccLen;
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

    // Realistic wait for phone LLM (Wi‑Fi/LTE + wiki fallbacks). Not instant.
    if (_awaitingAnswer && (millis() - _askStartedMs) > 90000) {
        _awaitingAnswer = false;
        snprintf(_answer, sizeof(_answer),
                 "Нет ответа от телефона за 90 с. Проверьте CGB AI и интернет.");
        _answerLen = strlen(_answer);
        strncpy(_source, "TIMEOUT", sizeof(_source) - 1);
        refreshBtStatus();
        _dirty = true;
    }
}

bool AiApp::update() {
    pollIncoming();
    // Sleep path no longer keeps a GATT peer — BLE is soft-stopped in onDisplaySleep().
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

    // Header BT chip: OFF when linked (explicit disconnect), else re-advertise
    if (hitRect(ev.x, ev.y, 300, 10, 100, 52)) {
        if (_bleConnected) {
            userDisconnect();
        } else if (!_bleReady) {
            startBle();
        } else if (g_adv) {
            g_adv->start();
            refreshBtStatus();
            _dirty = true;
        }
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

    // Full-width DISCONNECT when phone is linked
    if (_bleConnected && hitRect(ev.x, ev.y, 14, 208, 382, 40)) {
        userDisconnect();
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

    if (hitRect(ev.x, ev.y, 8, 8, 100, 48)) {
        _view = View::MAIN;
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 302, 8, 100, 48)) {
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
        int ky = kKbOriginY + r * kKbPitchY;
        for (int col = 0; col < kKbCols; ++col) {
            int kx = kKbOriginX + col * kKbPitchX;
            if (hitRect(ev.x, ev.y, kx, ky, kKbKeyW, kKbKeyH)) {
                utf8Append(_draft, _draftLen, sizeof(_draft), grid[r][col]);
                _dirty = true;
                return false;
            }
        }
    }
    if (hitRect(ev.x, ev.y, 4, 400, 110, 70)) {
        _kbPage = static_cast<KbPage>((static_cast<uint8_t>(_kbPage) + 1) % 4);
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 120, 400, 170, 70)) {
        utf8Append(_draft, _draftLen, sizeof(_draft), " ");
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 296, 400, 110, 70)) {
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
    c.drawTextCentered(348, 29, _bleConnected ? "OFF" : "BT", 2, pri, 1);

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

    // Explicit disconnect control (leave-AI keeps the link; only this drops it)
    const int statusY = _bleConnected ? 256 : 214;
    const int sourceY = _bleConnected ? 280 : 238;
    const int answerY = _bleConnected ? 298 : 258;
    const int answerH = _bleConnected ? 140 : 180;
    if (_bleConnected) {
        c.fillChamferRect(14, 208, 382, 40, 6, dark);
        c.drawChamferRect(14, 208, 382, 40, 6, 1, pri);
        c.drawTextCentered(205, 220, "DISCONNECT", 2, pri, 1);
    }

    char st[44];
    truncUtf8(st, sizeof(st), _status, 28);
    c.drawText(18, statusY, st, 2, mid, 1);
    if (_source[0]) {
        char src[28];
        snprintf(src, sizeof(src), "SRC %s", _source);
        c.drawText(18, sourceY, src, 1, dim, 1);
    } else {
        c.drawText(18, sourceY, "PHONE APP = INTERNET", 1, dim, 1);
    }

    // Answer box: full width of panel (scale 2 ≈ 12px/glyph → ~29 codepoints).
    c.fillChamferRect(14, answerY, 382, answerH, 8, dark);
    c.drawChamferRect(14, answerY, 382, answerH, 8, 1, dim);

    static constexpr int kAnsMaxCp = 29;
    static constexpr int kAnsMaxLines = 64;
    static char lines[kAnsMaxLines][96]; // room for Cyrillic UTF-8 (2+ bytes/cp)
    int lineCount = 0;
    if (_answer[0]) {
        size_t i = 0;
        size_t alen = strlen(_answer);
        while (i < alen && lineCount < kAnsMaxLines) {
            size_t bi = 0;
            int cps = 0;
            while (i < alen && cps < kAnsMaxCp && bi + 4 < sizeof(lines[0])) {
                size_t cl = utf8CharLen(static_cast<uint8_t>(_answer[i]));
                if (i + cl > alen) break;
                if (bi + cl >= sizeof(lines[0])) break;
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
    const int vis = _bleConnected ? 5 : 7;
    int maxScroll = (lineCount > vis) ? (lineCount - vis) : 0;
    if (_scrollY > maxScroll) _scrollY = maxScroll;
    if (_scrollY < 0) _scrollY = 0;
    if (lineCount == 0) {
        c.drawTextCentered(205, answerY + answerH / 2 - 8,
                           _awaitingAnswer ? "WAITING PHONE..." : "ANSWER APPEARS HERE",
                           2, dim, 1);
    } else {
        for (int row = 0; row < vis; ++row) {
            int li = _scrollY + row;
            if (li >= lineCount) break;
            c.drawText(22, answerY + 14 + row * 22, lines[li], 2, pri, 1);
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

    c.fillChamferRect(8, 8, 100, 48, 6, dark);
    c.drawChamferRect(8, 8, 100, 48, 6, 1, dim);
    c.drawTextCentered(58, 24, "НАЗАД", 2, pri, 1);
    c.drawTextCentered(205, 24, "ВОПРОС", 2, pri, 1);
    c.fillChamferRect(302, 8, 100, 48, 6, pri);
    c.drawTextCentered(352, 24, "ОТПР", 2, 0x0000, 1);

    c.fillChamferRect(8, 64, 394, 136, 8, dark);
    c.drawChamferRect(8, 64, 394, 136, 8, 1, pri);

    char lines[4][80] = {};
    int curL = 0, col = 0;
    size_t bi = 0;
    for (size_t i = 0; i < _draftLen;) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(_draft[i]));
        if (i + cl > _draftLen) break;
        if (col >= 26 || bi + cl >= sizeof(lines[0]) - 2) {
            lines[curL][bi] = '\0';
            if (curL < 3) { ++curL; col = 0; bi = 0; }
            else {
                memcpy(lines[0], lines[1], sizeof(lines[0]));
                memcpy(lines[1], lines[2], sizeof(lines[0]));
                memcpy(lines[2], lines[3], sizeof(lines[0]));
                lines[3][0] = '\0';
                col = 0; bi = 0;
            }
        }
        memcpy(lines[curL] + bi, _draft + i, cl);
        bi += cl;
        i += cl;
        ++col;
    }
    if (bi + 1 < sizeof(lines[0])) lines[curL][bi++] = '_';
    lines[curL][bi] = '\0';
    for (int l = 0; l <= curL && l < 4; ++l) {
        c.drawText(20, 78 + l * 28, lines[l], 2, pri, 1);
    }

    const char *(*grid)[11] = kKbRu;
    const char *modeLabel = "АБВ";
    if (_kbPage == KbPage::LOWER) { grid = kKbLower; modeLabel = "abc"; }
    else if (_kbPage == KbPage::UPPER) { grid = kKbUpper; modeLabel = "ABC"; }
    else if (_kbPage == KbPage::SYM) { grid = kKbSym; modeLabel = "123"; }

    for (int r = 0; r < 3; ++r) {
        int ky = kKbOriginY + r * kKbPitchY;
        for (int colIdx = 0; colIdx < kKbCols; ++colIdx) {
            int kx = kKbOriginX + colIdx * kKbPitchX;
            c.fillChamferRect(kx, ky, kKbKeyW, kKbKeyH, 4, dark);
            c.drawChamferRect(kx, ky, kKbKeyW, kKbKeyH, 4, 1, dim);
            // Center glyph in key (Х lives at row0 col10 — standard ЙЦУКЕН)
            c.drawTextCentered(kx + kKbKeyW / 2, ky + (kKbKeyH - 14) / 2,
                               grid[r][colIdx], 2, pri, 1);
        }
    }

    c.fillChamferRect(4, 400, 110, 70, 6, dark);
    c.drawChamferRect(4, 400, 110, 70, 6, 1, pri);
    c.drawTextCentered(59, 424, modeLabel, 2, pri, 1);
    c.fillChamferRect(120, 400, 170, 70, 6, dark);
    c.drawChamferRect(120, 400, 170, 70, 6, 1, dim);
    c.drawTextCentered(205, 424, "ПРОБЕЛ", 2, mid, 1);
    c.fillChamferRect(296, 400, 110, 70, 6, dark);
    c.drawChamferRect(296, 400, 110, 70, 6, 1, pri);
    c.drawTextCentered(351, 424, "УДАЛ", 2, pri, 1);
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
