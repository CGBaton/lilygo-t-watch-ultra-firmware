#include "EspApp.h"
#include "../../hw/SdManager.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_idf_version.h>
#include <esp_mac.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

EspApp *EspApp::s_active = nullptr;

namespace {

static constexpr uint32_t kScanBurstMs        = 3500;
static constexpr uint32_t kBurstStepMs        = 700;
static constexpr uint32_t kIdleScanStepMs     = 2000;
static constexpr uint32_t kHeartbeatStepMs    = 2500;
static constexpr uint32_t kOnlineTimeoutMs    = 8000;
static constexpr uint32_t kConnectRetryMs     = 600;
static constexpr uint32_t kSliderThrottleMs   = 70;

static constexpr int kContentX     = 18;
static constexpr int kContentW     = 374;
static constexpr int kHalfW        = 182;
static constexpr int kHalfGap      = 10;
static constexpr int kRowGap       = 10;
static constexpr int kViewportTop  = 78;
static constexpr int kViewportBot  = 434; // leaves room for bottom bar if scrollable
static constexpr int kViewportH    = kViewportBot - kViewportTop;

static bool hitRect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < (x + w) && py >= y && py < (y + h);
}

static bool hitCircleWidget(int px, int py, int x, int y, int w, int h) {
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

// 4-page UTF-8 keyboard (identical layout to ChatApp / NotesApp)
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

#if ESP_IDF_VERSION_MAJOR >= 5
static void espNowRecvV5(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    if (!info) return;
    int8_t rssi = 0;
    bool hasRssi = false;
    if (info->rx_ctrl) {
        rssi = static_cast<int8_t>(info->rx_ctrl->rssi);
        hasRssi = true;
    }
    EspApp::onEspNowRecvRaw(info->src_addr, data, len, rssi, hasRssi);
}
#endif

} // namespace

// =============================================================================
// Static ESP-NOW Trampoline & UTF-8 Helpers
// =============================================================================

void EspApp::espNowRecvV4(const uint8_t *mac, const uint8_t *data, int len) {
    onEspNowRecvRaw(mac, data, len, 0, false);
}

void EspApp::onEspNowRecvRaw(const uint8_t *mac, const uint8_t *data, int len, int8_t rssi, bool hasRssi) {
    EspApp *inst = s_active;
    if (!inst) return;
    inst->enqueueRxFromTask(mac, data, len, rssi, hasRssi);
}

void EspApp::enqueueRxFromTask(const uint8_t *mac, const uint8_t *data, int len, int8_t rssi, bool hasRssi) {
    if (!mac || !cgbEspValidatePacket(data, len)) return;

    portENTER_CRITICAL_ISR(&_rxMux);
    int next = (_rxHead + 1) % RX_QUEUE_SIZE;
    if (next != _rxTail) {
        memcpy(_rxQueue[_rxHead].mac, mac, 6);
        _rxQueue[_rxHead].rssi    = rssi;
        _rxQueue[_rxHead].hasRssi = hasRssi;
        memset(&_rxQueue[_rxHead].pkt, 0, sizeof(CgbEspPacket));
        memcpy(&_rxQueue[_rxHead].pkt, data, static_cast<size_t>(len));
        _rxHead = next;
    }
    portEXIT_CRITICAL_ISR(&_rxMux);
}

void EspApp::utf8PopBack(char *buf, size_t &len) {
    if (len == 0) return;
    size_t i = len - 1;
    while (i > 0 && (static_cast<uint8_t>(buf[i]) & 0xC0) == 0x80) {
        --i;
    }
    len = i;
    buf[len] = '\0';
}

void EspApp::utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str) {
    if (!utf8Str) return;
    size_t add = strlen(utf8Str);
    if (len + add + 1 > cap) return;
    memcpy(buf + len, utf8Str, add);
    len += add;
    buf[len] = '\0';
}

// =============================================================================
// Lifecycle
// =============================================================================

void EspApp::onEnter(HardwareManager &hw, ThemeManager &themes) {
    (void)themes;
    // Free shared SPI SD before ESP-NOW (same failure mode as CHAT + SD).
    SdManager::instance().releaseForRadio(hw);
    _view          = View::DEVICES;
    _hasTarget     = false;
    _targetOnline  = false;
    _uiCommitted   = false;
    _remoteTorch   = false;
    _toastUntilMs  = 0;
    _toastText[0]  = '\0';
    _heldBtnIdx    = -1;
    _dragSliderIdx = -1;
    _heldDpadIdx   = -1;
    _heldDpadDir   = DPAD_STOP;
    _devicePage    = 0;
    _scrollY       = 0;

    // Mark previously known devices offline until fresh hello arrives
    for (int i = 0; i < _deviceCount; ++i) {
        _devices[i].online = false;
    }

    startEspNow();

    // Start immediate discovery burst
    _scanning           = true;
    _scanEndMs          = millis() + kScanBurstMs;
    _lastScanTxMs       = 0;
    _lastPresenceCheckMs = millis();
    sendWatchScan(hw);
    _lastScanTxMs = millis();

    _dirty = true;
}

void EspApp::onExit(HardwareManager &hw, ThemeManager &themes) {
    if (_remoteTorch) {
        _remoteTorch = false;
        hw.display().setBrightness(themes.brightness());
    }

    releaseHeldControl();

    if (_radioActive) {
        if (_hasTarget) {
            sendBye(_targetMac);
            delay(12);
            sendBye(_targetMac);
            delay(8);
        }
        sendBye(CGB_ESP_BCAST_MAC);
        delay(10);
    }

    _hasTarget     = false;
    _targetOnline  = false;
    _uiCommitted   = false;
    _scanning      = false;
    _toastUntilMs  = 0;
    stopEspNow();
}

// =============================================================================
// ESP-NOW Transport (Fixed Channel 1)
// =============================================================================

bool EspApp::startEspNow() {
    if (_radioActive) return true;
    if (!_radioAllowed) {
        Serial.println("[ESP] ESP-NOW skipped — ESP-NOW OFF in PROCESSES");
        return false;
    }

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, false);

    esp_wifi_set_promiscuous(true);
    esp_wifi_set_channel(CGB_ESP_CHANNEL, WIFI_SECOND_CHAN_NONE);
    esp_wifi_set_promiscuous(false);

    esp_read_mac(_myMac, ESP_MAC_WIFI_STA);
    snprintf(_watchName, sizeof(_watchName), "CGB-%02X%02X", _myMac[4], _myMac[5]);

    esp_now_deinit();
    if (esp_now_init() != ESP_OK) {
        Serial.println("[ESP] esp_now_init FAILED");
        WiFi.mode(WIFI_OFF);
        return false;
    }

    portENTER_CRITICAL(&_rxMux);
    _rxHead = 0;
    _rxTail = 0;
    portEXIT_CRITICAL(&_rxMux);

    s_active = this;
#if ESP_IDF_VERSION_MAJOR >= 5
    esp_now_register_recv_cb(espNowRecvV5);
#else
    esp_now_register_recv_cb(EspApp::espNowRecvV4);
#endif

    ensurePeer(CGB_ESP_BCAST_MAC);

    _radioActive = true;
    Serial.printf("[ESP] ESP-NOW ready CH=%u MAC=%02X:%02X:%02X:%02X:%02X:%02X\n",
                  CGB_ESP_CHANNEL,
                  _myMac[0], _myMac[1], _myMac[2], _myMac[3], _myMac[4], _myMac[5]);
    return true;
}

void EspApp::stopEspNow() {
    if (!_radioActive) return;

    s_active  = nullptr;
    _scanning = false;
    esp_now_unregister_recv_cb();
    esp_now_deinit();
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_OFF);

    _radioActive = false;
    Serial.println("[ESP] ESP-NOW stopped -> WIFI_OFF");
}

bool EspApp::ensurePeer(const uint8_t mac[6]) {
    if (!mac || !_radioActive) return false;
    if (esp_now_is_peer_exist(mac)) return true;

    esp_now_peer_info_t p = {};
    memcpy(p.peer_addr, mac, 6);
    p.channel = CGB_ESP_CHANNEL;
    p.ifidx   = WIFI_IF_STA;
    p.encrypt = false;
    return (esp_now_add_peer(&p) == ESP_OK);
}

bool EspApp::sendRaw(const uint8_t destMac[6], const void *buf, size_t len) {
    if (!_radioActive || !destMac || !buf || len == 0) return false;
    ensurePeer(destMac);
    esp_err_t err = esp_now_send(destMac, reinterpret_cast<const uint8_t *>(buf), len);
    return (err == ESP_OK);
}

bool EspApp::sendWatchScan(HardwareManager &hw) {
    CgbEspWatchScanPkt pkt = {};
    cgbEspInitHeader(pkt.hdr, ESP_PKT_WATCH_SCAN, ++_txSeq);
    cgbEspCopyStr(pkt.watchName, sizeof(pkt.watchName), _watchName);
    BatteryInfo bi = hw.getBatteryInfo();
    pkt.batteryPct = (bi.percent >= 0 && bi.percent <= 100) ? static_cast<int8_t>(bi.percent) : -1;
    return sendRaw(CGB_ESP_BCAST_MAC, &pkt, sizeof(pkt));
}

bool EspApp::sendConnect(const uint8_t destMac[6]) {
    CgbEspConnectPkt pkt = {};
    cgbEspInitHeader(pkt.hdr, ESP_PKT_CONNECT, ++_txSeq);
    cgbEspCopyStr(pkt.watchName, sizeof(pkt.watchName), _watchName);
    return sendRaw(destMac, &pkt, sizeof(pkt));
}

bool EspApp::sendCtrlEvent(uint8_t widgetId, CgbEspEventType ev, int16_t val, const char *text) {
    if (!_hasTarget) return false;
    CgbEspCtrlEventPkt pkt = {};
    cgbEspInitHeader(pkt.hdr, ESP_PKT_CTRL_EVENT, ++_txSeq);
    pkt.widgetId = widgetId;
    pkt.event    = static_cast<uint8_t>(ev);
    pkt.value    = val;
    if (text) cgbEspCopyStr(pkt.text, sizeof(pkt.text), text);
    return sendRaw(_targetMac, &pkt, sizeof(pkt));
}

bool EspApp::sendWatchInfo(HardwareManager &hw, ThemeManager &themes) {
    if (!_hasTarget) return false;
    BatteryInfo bi = hw.getBatteryInfo();
    WatchTime wt   = hw.getTime();

    CgbEspWatchInfoPkt pkt = {};
    cgbEspInitHeader(pkt.hdr, ESP_PKT_WATCH_INFO, ++_txSeq);
    pkt.batteryPct = (bi.percent >= 0 && bi.percent <= 100) ? static_cast<int8_t>(bi.percent) : -1;
    pkt.charging   = bi.charging ? 1 : 0;
    pkt.brightness = themes.brightness();
    pkt.theme      = themes.themeIndex();
    pkt.year       = wt.year;
    pkt.month      = wt.month;
    pkt.day        = wt.day;
    pkt.hour       = wt.hour;
    pkt.minute     = wt.minute;
    pkt.second     = wt.second;
    return sendRaw(_targetMac, &pkt, sizeof(pkt));
}

bool EspApp::sendHeartbeat() {
    if (!_hasTarget) return false;
    CgbEspHeartbeatPkt pkt = {};
    cgbEspInitHeader(pkt.hdr, ESP_PKT_HEARTBEAT, ++_txSeq);
    pkt.role = 1; // Watch
    return sendRaw(_targetMac, &pkt, sizeof(pkt));
}

void EspApp::sendBye(const uint8_t destMac[6]) {
    CgbEspByePkt pkt = {};
    cgbEspInitHeader(pkt.hdr, ESP_PKT_BYE, ++_txSeq);
    pkt.reason = 0;
    sendRaw(destMac, &pkt, sizeof(pkt));
}

// =============================================================================
// Device Discovery, Session & Widget State
// =============================================================================

int EspApp::findDeviceByMac(const uint8_t mac[6]) const {
    for (int i = 0; i < _deviceCount; ++i) {
        if (memcmp(_devices[i].mac, mac, 6) == 0) return i;
    }
    return -1;
}

int EspApp::upsertDevice(const uint8_t mac[6], const CgbEspDevHelloPkt &hello,
                         int8_t rssi, bool hasRssi, uint32_t nowMs) {
    if (memcmp(mac, _myMac, 6) == 0) return -1;

    int idx = findDeviceByMac(mac);
    if (idx < 0) {
        if (_deviceCount < MAX_DEVICES) {
            idx = _deviceCount++;
        } else {
            // Evict stalest offline device, else oldest
            int victim = 0;
            uint32_t oldest = 0xFFFFFFFFu;
            for (int i = 0; i < MAX_DEVICES; ++i) {
                if (!_devices[i].online) {
                    victim = i;
                    break;
                }
                if (_devices[i].lastSeenMs < oldest) {
                    oldest = _devices[i].lastSeenMs;
                    victim = i;
                }
            }
            idx = victim;
        }
        memset(&_devices[idx], 0, sizeof(DeviceInfo));
        memcpy(_devices[idx].mac, mac, 6);
    }

    DeviceInfo &d = _devices[idx];
    cgbEspCopyStr(d.name, sizeof(d.name), hello.devName[0] ? hello.devName : "ESP-DEV");
    cgbEspCopyStr(d.desc, sizeof(d.desc), hello.devDesc);
    d.widgetCount = hello.widgetCount;
    d.flags       = hello.flags;
    d.caps        = hello.caps;
    if (hasRssi) {
        d.rssi    = rssi;
        d.hasRssi = true;
    }
    d.lastSeenMs = nowMs;
    d.online     = true;
    return idx;
}

void EspApp::connectToDevice(int devIdx) {
    if (devIdx < 0 || devIdx >= _deviceCount) return;

    const DeviceInfo &d = _devices[devIdx];
    memcpy(_targetMac, d.mac, 6);
    cgbEspCopyStr(_targetName, sizeof(_targetName), d.name);

    _hasTarget      = true;
    _targetOnline   = true;
    _uiCommitted    = false;
    _connectRetried = false;
    _connectSentMs  = millis();
    _lastTargetRxMs = millis();
    _lastHbTxMs     = millis();
    _scrollY        = 0;
    _heldBtnIdx     = -1;
    _dragSliderIdx  = -1;
    _heldDpadIdx    = -1;
    _heldDpadDir    = DPAD_STOP;
    clearUiWidgets();

    ensurePeer(_targetMac);
    sendConnect(_targetMac);

    _view  = View::CONTROL;
    _dirty = true;
    Serial.printf("[ESP] Connecting to %s (%02X:%02X:%02X:%02X:%02X:%02X)\n",
                  _targetName,
                  _targetMac[0], _targetMac[1], _targetMac[2],
                  _targetMac[3], _targetMac[4], _targetMac[5]);
}

void EspApp::disconnectCurrent(bool notifyPeer) {
    releaseHeldControl();
    if (_hasTarget && notifyPeer && _radioActive) {
        sendBye(_targetMac);
    }
    _hasTarget     = false;
    _targetOnline  = false;
    _uiCommitted   = false;
    _scrollY       = 0;
    _toastUntilMs  = 0;
    _view          = View::DEVICES;
    _lastScanTxMs  = 0; // trigger fresh scan on return
    _dirty         = true;
}

void EspApp::clearUiWidgets() {
    _widgetCount   = 0;
    _contentHeight = 0;
    _scrollY       = 0;
    _heldBtnIdx    = -1;
    _dragSliderIdx = -1;
    _heldDpadIdx   = -1;
    _heldDpadDir   = DPAD_STOP;
}

void EspApp::upsertWidget(const CgbEspUiWidgetPkt &wp) {
    int slot = -1;
    for (int i = 0; i < _widgetCount; ++i) {
        if (_widgets[i].id == wp.id) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (_widgetCount >= CGB_ESP_MAX_WIDGETS) return;
        slot = _widgetCount++;
    }

    WidgetItem &w = _widgets[slot];
    memset(&w, 0, sizeof(w));
    w.id     = wp.id;
    w.type   = wp.type;
    w.flags  = wp.flags;
    w.minVal = wp.minVal;
    w.maxVal = (wp.maxVal >= wp.minVal) ? wp.maxVal : wp.minVal;
    w.step   = (wp.step > 0) ? wp.step : 1;
    w.value  = wp.value;
    cgbEspCopyStr(w.label, sizeof(w.label), wp.label);
    cgbEspCopyStr(w.text,  sizeof(w.text),  wp.text);
}

void EspApp::rebuildLayout() {
    auto calcWidgetHeight = [](const WidgetItem &item, bool pairedHalf) -> int {
        if ((item.type == W_BUTTON || item.type == W_TOGGLE) && (item.flags & WFLAG_CIRCLE)) {
            return pairedHalf ? 156 : 188;
        }
        switch (item.type) {
            case W_BUTTON: return 62;
            case W_TOGGLE: return 62;
            case W_SLIDER: return 84;
            case W_VALUE:  return 66;
            case W_DPAD:   return 196;
            case W_INPUT:  return 66;
            default:       return 62;
        }
    };

    int y = 0;
    int i = 0;
    while (i < _widgetCount) {
        WidgetItem &w = _widgets[i];
        bool canHalf = ((w.flags & WFLAG_HALF_WIDTH) != 0) &&
                       (w.type != W_SLIDER) && (w.type != W_DPAD);

        if (canHalf && (i + 1 < _widgetCount)) {
            WidgetItem &w2 = _widgets[i + 1];
            bool canHalf2 = ((w2.flags & WFLAG_HALF_WIDTH) != 0) &&
                            (w2.type != W_SLIDER) && (w2.type != W_DPAD);
            if (canHalf2) {
                int h1 = calcWidgetHeight(w, true);
                int h2 = calcWidgetHeight(w2, true);
                int rowH = (h1 > h2) ? h1 : h2;
                w.x  = kContentX;
                w.y  = y;
                w.w  = kHalfW;
                w.h  = rowH;

                w2.x = kContentX + kHalfW + kHalfGap;
                w2.y = y;
                w2.w = kHalfW;
                w2.h = rowH;

                y += rowH + kRowGap;
                i += 2;
                continue;
            }
        }

        int h = calcWidgetHeight(w, false);
        w.x = kContentX;
        w.y = y;
        w.w = kContentW;
        w.h = h;
        y += h + kRowGap;
        ++i;
    }

    _contentHeight = (y > 0) ? (y - kRowGap) : 0;
    int maxScroll = (_contentHeight > kViewportH) ? (_contentHeight - kViewportH) : 0;
    if (_scrollY > maxScroll) _scrollY = maxScroll;
    if (_scrollY < 0) _scrollY = 0;
}

void EspApp::releaseHeldControl() {
    if (_heldBtnIdx >= 0 && _heldBtnIdx < _widgetCount) {
        sendCtrlEvent(_widgets[_heldBtnIdx].id, EV_RELEASE, 0);
        _heldBtnIdx = -1;
        _dirty = true;
    }
    if (_heldDpadIdx >= 0 && _heldDpadIdx < _widgetCount) {
        if (_heldDpadDir != DPAD_STOP) {
            sendCtrlEvent(_widgets[_heldDpadIdx].id, EV_DPAD, DPAD_STOP);
        }
        _heldDpadIdx = -1;
        _heldDpadDir = DPAD_STOP;
        _dirty = true;
    }
    _dragSliderIdx = -1;
}

void EspApp::handleWatchCmd(const CgbEspWatchCmdPkt &cmd,
                            HardwareManager &hw,
                            ThemeManager &themes,
                            bool &outRequestWake) {
    if (!_allowWatchCmd) return;

    switch (cmd.cmd) {
        case WCMD_TOAST: {
            cgbEspCopyStr(_toastText, sizeof(_toastText), cmd.text);
            int dur = cmd.param;
            if (dur <= 0) dur = 3000;
            if (dur < 500) dur = 500;
            if (dur > 10000) dur = 10000;
            _toastUntilMs = millis() + static_cast<uint32_t>(dur);
            _dirty = true;
            break;
        }
        case WCMD_VIBRATE: {
            int eff = cmd.param;
            if (eff <= 0 || eff > 123) eff = 47;
            hw.hapticAlert(static_cast<uint8_t>(eff));
            break;
        }
        case WCMD_BRIGHTNESS: {
            int br = cmd.param;
            if (br < 15) br = 15;
            if (br > 255) br = 255;
            themes.setBrightness(static_cast<uint8_t>(br));
            if (!_remoteTorch) {
                hw.display().setBrightness(static_cast<uint8_t>(br));
            }
            _dirty = true;
            break;
        }
        case WCMD_TORCH: {
            bool on = (cmd.param != 0);
            if (on != _remoteTorch) {
                _remoteTorch = on;
                hw.display().setBrightness(_remoteTorch ? 255 : themes.brightness());
                if (_remoteTorch) outRequestWake = true;
                _dirty = true;
            }
            break;
        }
        case WCMD_WAKE: {
            outRequestWake = true;
            _dirty = true;
            break;
        }
        case WCMD_THEME: {
            if (cmd.param >= 0 && cmd.param < ThemeManager::THEME_COUNT) {
                themes.setTheme(static_cast<uint8_t>(cmd.param));
                _dirty = true;
            }
            break;
        }
        case WCMD_GET_INFO: {
            sendWatchInfo(hw, themes);
            break;
        }
        case WCMD_DISCONNECT: {
            if (_remoteTorch) {
                _remoteTorch = false;
                hw.display().setBrightness(themes.brightness());
            }
            disconnectCurrent(false);
            break;
        }
        default:
            break;
    }
}

void EspApp::processRxItem(const RxItem &item,
                           HardwareManager &hw,
                           ThemeManager &themes,
                           bool &outRequestWake) {
    const uint32_t now = millis();
    const CgbEspPacket &p = item.pkt;
    const bool fromTarget = _hasTarget && (memcmp(item.mac, _targetMac, 6) == 0);

    if (fromTarget) {
        _lastTargetRxMs = now;
        if (!_targetOnline) {
            _targetOnline = true;
            _dirty = true;
        }
    }

    switch (p.hdr.type) {
        case ESP_PKT_DEV_HELLO: {
            upsertDevice(item.mac, p.hello, item.rssi, item.hasRssi, now);
            _dirty = true;
            break;
        }
        case ESP_PKT_UI_CLEAR: {
            if (!fromTarget) break;
            clearUiWidgets();
            _uiCommitted = false;
            _dirty = true;
            break;
        }
        case ESP_PKT_UI_WIDGET: {
            if (!fromTarget) break;
            upsertWidget(p.uiWidget);
            break;
        }
        case ESP_PKT_UI_COMMIT: {
            if (!fromTarget) break;
            rebuildLayout();
            _uiCommitted = true;
            _dirty = true;
            break;
        }
        case ESP_PKT_UI_STATE: {
            if (!fromTarget) break;
            for (int i = 0; i < _widgetCount; ++i) {
                if (_widgets[i].id == p.uiState.widgetId) {
                    uint8_t m = p.uiState.mask;
                    if (m == 0) m = STATE_UPD_VALUE | STATE_UPD_TEXT;
                    if (m & STATE_UPD_VALUE) _widgets[i].value = p.uiState.value;
                    if (m & STATE_UPD_TEXT)  cgbEspCopyStr(_widgets[i].text, sizeof(_widgets[i].text), p.uiState.text);
                    if (m & STATE_UPD_FLAGS) {
                        uint8_t layoutMask = WFLAG_HALF_WIDTH | WFLAG_CIRCLE;
                        uint8_t oldLayout = _widgets[i].flags & layoutMask;
                        _widgets[i].flags = p.uiState.flags;
                        uint8_t newLayout = _widgets[i].flags & layoutMask;
                        if (oldLayout != newLayout) rebuildLayout();
                    }
                    _dirty = true;
                    break;
                }
            }
            break;
        }
        case ESP_PKT_WATCH_CMD: {
            if (!fromTarget) break;
            handleWatchCmd(p.watchCmd, hw, themes, outRequestWake);
            break;
        }
        case ESP_PKT_HEARTBEAT: {
            // Already refreshed _lastTargetRxMs if fromTarget
            int dIdx = findDeviceByMac(item.mac);
            if (dIdx >= 0) {
                _devices[dIdx].lastSeenMs = now;
                _devices[dIdx].online     = true;
            }
            break;
        }
        case ESP_PKT_BYE: {
            int dIdx = findDeviceByMac(item.mac);
            if (dIdx >= 0) {
                _devices[dIdx].online = false;
                _devices[dIdx].flags &= static_cast<uint8_t>(~DEV_FLAG_REQ_CONNECT);
                _dirty = true;
            }
            if (fromTarget) {
                _targetOnline = false;
                _dirty = true;
            }
            break;
        }
        default:
            break;
    }
}

// =============================================================================
// Main Non-Blocking Update Loop
// =============================================================================

bool EspApp::update(HardwareManager &hw, ThemeManager &themes, bool &outRequestWake) {
    outRequestWake = false;
    if (!_radioActive) return false;

    // 1. Drain RX queue
    for (int n = 0; n < 16; ++n) {
        RxItem item;
        bool hasItem = false;
        portENTER_CRITICAL(&_rxMux);
        if (_rxTail != _rxHead) {
            item = _rxQueue[_rxTail];
            _rxTail = (_rxTail + 1) % RX_QUEUE_SIZE;
            hasItem = true;
        }
        portEXIT_CRITICAL(&_rxMux);
        if (!hasItem) break;
        processRxItem(item, hw, themes, outRequestWake);
    }

    const uint32_t now = millis();

    // Safety release if finger lifted outside touch handler
    if (!hw.isTouching() && (_heldBtnIdx >= 0 || _heldDpadIdx >= 0 || _dragSliderIdx >= 0)) {
        releaseHeldControl();
    }

    // 2. Toast expiration
    if (_toastUntilMs != 0 && static_cast<int32_t>(now - _toastUntilMs) >= 0) {
        _toastUntilMs = 0;
        _toastText[0] = '\0';
        _dirty = true;
    }

    // 3. Discovery scans on DEVICES screen
    if (_view == View::DEVICES) {
        if (_scanning && static_cast<int32_t>(now - _scanEndMs) >= 0) {
            _scanning = false;
            _dirty = true;
        }
        uint32_t step = _scanning ? kBurstStepMs : kIdleScanStepMs;
        if (_lastScanTxMs == 0 || (now - _lastScanTxMs) >= step) {
            _lastScanTxMs = now;
            sendWatchScan(hw);
        }
    }

    // 4. Connected session retry & heartbeat
    if (_hasTarget) {
        if (!_uiCommitted && !_connectRetried && (now - _connectSentMs) >= kConnectRetryMs) {
            _connectRetried = true;
            sendConnect(_targetMac);
        }
        if ((now - _lastHbTxMs) >= kHeartbeatStepMs) {
            _lastHbTxMs = now;
            sendHeartbeat();
        }
        if (_targetOnline && (now - _lastTargetRxMs) >= kOnlineTimeoutMs) {
            _targetOnline = false;
            _dirty = true;
        }
    }

    // 5. Device list online expiry
    if ((now - _lastPresenceCheckMs) >= 1000u) {
        _lastPresenceCheckMs = now;
        for (int i = 0; i < _deviceCount; ++i) {
            if (_devices[i].online && (now - _devices[i].lastSeenMs) >= kOnlineTimeoutMs) {
                _devices[i].online = false;
                _devices[i].flags &= static_cast<uint8_t>(~DEV_FLAG_REQ_CONNECT);
                _dirty = true;
            }
        }
    }

    bool wasDirty = _dirty;
    _dirty = false;
    return wasDirty;
}

// =============================================================================
// Touch Handling
// =============================================================================

bool EspApp::handleTouch(const TouchEvent &ev, HardwareManager &hw, ThemeManager &themes) {
    // Remote torch overlay: tap anywhere to dismiss and restore brightness
    if (_remoteTorch) {
        if (ev.type == GestureType::TAP || ev.type == GestureType::RELEASE) {
            _remoteTorch = false;
            hw.display().setBrightness(themes.brightness());
            _dirty = true;
        }
        return false;
    }

    switch (_view) {
        case View::DEVICES:  return handleDevicesTouch(ev, hw);
        case View::CONTROL:  return handleControlTouch(ev, hw, themes);
        case View::KEYBOARD: return handleKeyboardTouch(ev);
    }
    return false;
}

bool EspApp::handleDevicesTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        return true; // exit ESP app -> APPS_GRID
    }
    if (ev.type != GestureType::TAP) return false;

    // Top bar ESC (left)
    if (hitRect(ev.x, ev.y, 10, 10, 90, 56)) {
        return true;
    }

    // Top bar SCAN (right) or bottom SCAN DEVICES button
    if (hitRect(ev.x, ev.y, 304, 10, 98, 56) || hitRect(ev.x, ev.y, 18, 432, 278, 54)) {
        _scanning     = true;
        _scanEndMs    = millis() + kScanBurstMs;
        _lastScanTxMs = millis();
        sendWatchScan(hw);
        _dirty = true;
        return false;
    }

    // Build sorted device index list: online+REQ first, then online, then offline
    int order[MAX_DEVICES];
    int count = 0;
    for (int i = 0; i < _deviceCount; ++i) {
        if (_devices[i].online && (_devices[i].flags & DEV_FLAG_REQ_CONNECT)) order[count++] = i;
    }
    for (int i = 0; i < _deviceCount; ++i) {
        if (_devices[i].online && !(_devices[i].flags & DEV_FLAG_REQ_CONNECT)) order[count++] = i;
    }
    for (int i = 0; i < _deviceCount; ++i) {
        if (!_devices[i].online) order[count++] = i;
    }

    const int rowsPerPage = 4;
    const int totalPages  = (count > 0) ? ((count - 1) / rowsPerPage + 1) : 1;
    if (_devicePage >= totalPages) _devicePage = totalPages - 1;

    // Page button (bottom right)
    if (hitRect(ev.x, ev.y, 306, 432, 86, 54)) {
        if (totalPages > 1) {
            _devicePage = (_devicePage + 1) % totalPages;
            _dirty = true;
        }
        return false;
    }

    // Device cards (y = 112 + r*76, h = 68)
    int startIdx = _devicePage * rowsPerPage;
    for (int r = 0; r < rowsPerPage; ++r) {
        int oi = startIdx + r;
        if (oi >= count) break;
        int ry = 112 + r * 76;
        if (hitRect(ev.x, ev.y, 18, ry, 374, 68)) {
            connectToDevice(order[oi]);
            return false;
        }
    }
    return false;
}

void EspApp::applySliderFromX(WidgetItem &w, int touchX, bool forceSend) {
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
        _dirty  = true;
        if (forceSend || (now - _lastSliderTxMs) >= kSliderThrottleMs) {
            _lastSliderTxMs = now;
            sendCtrlEvent(w.id, EV_CHANGE, w.value);
        }
    }
}

int16_t EspApp::dpadDirAtPoint(const WidgetItem &w, int px, int py) const {
    int sy = kViewportTop + w.y - _scrollY;
    int cx = w.x + w.w / 2;
    int cy = sy + 26 + (w.h - 32) / 2; // centered below label

    // 5 crisp zones inside the geometric cross:
    // Center: [cx-34..cx+34, cy-24..cy+24]
    if (hitRect(px, py, cx - 34, cy - 24, 68, 48)) return DPAD_CENTER;
    // UP: [cx-44..cx+44, cy-80..cy-26]
    if (hitRect(px, py, cx - 44, cy - 82, 88, 56)) return DPAD_UP;
    // DOWN: [cx-44..cx+44, cy+26..cy+82]
    if (hitRect(px, py, cx - 44, cy + 26, 88, 56)) return DPAD_DOWN;
    // LEFT: [cx-132..cx-38, cy-30..cy+30]
    if (hitRect(px, py, cx - 134, cy - 32, 96, 64)) return DPAD_LEFT;
    // RIGHT: [cx+38..cx+134, cy-30..cy+30]
    if (hitRect(px, py, cx + 38, cy - 32, 96, 64)) return DPAD_RIGHT;
    return -1;
}

bool EspApp::handleControlTouch(const TouchEvent &ev, HardwareManager &hw, ThemeManager &themes) {
    (void)hw;
    (void)themes;

    // Handle active drag / hold events first
    if (ev.type == GestureType::DRAG) {
        // Active slider drag
        if (_dragSliderIdx >= 0 && _dragSliderIdx < _widgetCount) {
            applySliderFromX(_widgets[_dragSliderIdx], ev.x, false);
            return false;
        }
        // Active D-pad hold
        if (_heldDpadIdx >= 0 && _heldDpadIdx < _widgetCount) {
            int16_t dir = dpadDirAtPoint(_widgets[_heldDpadIdx], ev.x, ev.y);
            if (dir >= 0 && dir != _heldDpadDir) {
                _heldDpadDir = dir;
                sendCtrlEvent(_widgets[_heldDpadIdx].id, EV_DPAD, _heldDpadDir);
                _dirty = true;
            }
            return false;
        }
        // Check if touch just started inside a slider track, D-pad, or momentary button
        if (_uiCommitted && ev.y >= kViewportTop && ev.y < kViewportBot) {
            for (int i = 0; i < _widgetCount; ++i) {
                WidgetItem &w = _widgets[i];
                if (w.flags & WFLAG_DISABLED) continue;
                int sy = kViewportTop + w.y - _scrollY;
                if (sy + w.h <= kViewportTop || sy >= kViewportBot) continue;

                if (w.type == W_SLIDER) {
                    if (hitRect(ev.startX, ev.startY, w.x + 54, sy + 32, w.w - 108, w.h - 32)) {
                        _dragSliderIdx = static_cast<int8_t>(i);
                        applySliderFromX(w, ev.x, false);
                        return false;
                    }
                } else if (w.type == W_DPAD) {
                    if (hitRect(ev.startX, ev.startY, w.x, sy, w.w, w.h)) {
                        int16_t dir = dpadDirAtPoint(w, ev.x, ev.y);
                        if (dir > 0) { // UP/DOWN/LEFT/RIGHT press immediately
                            _heldDpadIdx = static_cast<int8_t>(i);
                            _heldDpadDir = dir;
                            sendCtrlEvent(w.id, EV_DPAD, dir);
                            _dirty = true;
                        }
                        return false;
                    }
                } else if (w.type == W_BUTTON) {
                    bool hitBtn = (w.flags & WFLAG_CIRCLE)
                                      ? hitCircleWidget(ev.startX, ev.startY, w.x, sy, w.w, w.h)
                                      : hitRect(ev.startX, ev.startY, w.x, sy, w.w, w.h);
                    if (_heldBtnIdx < 0 && hitBtn) {
                        _heldBtnIdx = static_cast<int8_t>(i);
                        sendCtrlEvent(w.id, EV_PRESS, 1);
                        _dirty = true;
                        return false;
                    }
                }
            }
        }
        return false;
    }

    if (ev.type == GestureType::RELEASE) {
        if (_dragSliderIdx >= 0 && _dragSliderIdx < _widgetCount) {
            applySliderFromX(_widgets[_dragSliderIdx], ev.x, true);
            _dragSliderIdx = -1;
            return false;
        }
        releaseHeldControl();
        return false;
    }

    // Vertical scroll swipes when not dragging slider/dpad
    if ((ev.type == GestureType::SWIPE_UP || ev.type == GestureType::SWIPE_DOWN) &&
        _dragSliderIdx < 0 && _heldDpadIdx < 0) {
        releaseHeldControl();
        int maxScroll = (_contentHeight > kViewportH) ? (_contentHeight - kViewportH) : 0;
        if (maxScroll > 0) {
            if (ev.type == GestureType::SWIPE_UP) {
                _scrollY += 150;
                if (_scrollY > maxScroll) _scrollY = maxScroll;
            } else {
                _scrollY -= 150;
                if (_scrollY < 0) _scrollY = 0;
            }
            _dirty = true;
        }
        return false;
    }

    if (ev.type == GestureType::SWIPE_RIGHT && _dragSliderIdx < 0 && _heldDpadIdx < 0) {
        disconnectCurrent(true);
        return false;
    }

    if (ev.type != GestureType::TAP) return false;

    // Dismiss toast on tap inside toast banner
    if (_toastUntilMs != 0 && hitRect(ev.x, ev.y, 16, 424, 378, 62)) {
        _toastUntilMs = 0;
        _toastText[0] = '\0';
        _dirty = true;
        return false;
    }

    // Release any held button/dpad on TAP completion (and fire EV_CLICK for button!)
    int8_t clickedBtn = _heldBtnIdx;
    int8_t releasedDpad = _heldDpadIdx;
    if (clickedBtn >= 0 || releasedDpad >= 0 || _dragSliderIdx >= 0) {
        if (_dragSliderIdx >= 0 && _dragSliderIdx < _widgetCount) {
            applySliderFromX(_widgets[_dragSliderIdx], ev.x, true);
            _dragSliderIdx = -1;
            return false;
        }
        releaseHeldControl();
        if (clickedBtn >= 0 && clickedBtn < _widgetCount) {
            sendCtrlEvent(_widgets[clickedBtn].id, EV_CLICK, 1);
            return false;
        }
        if (releasedDpad >= 0) {
            return false;
        }
    }

    // Top bar BACK (disconnect -> DEVICES)
    if (hitRect(ev.x, ev.y, 10, 10, 90, 56)) {
        disconnectCurrent(true);
        return false;
    }

    // Top bar CMD:ON / CMD:OFF permission toggle
    if (hitRect(ev.x, ev.y, 294, 10, 108, 56)) {
        _allowWatchCmd = !_allowWatchCmd;
        _dirty = true;
        return false;
    }

    // Waiting state RETRY button
    if (!_uiCommitted) {
        if (hitRect(ev.x, ev.y, 115, 292, 180, 56)) {
            _connectSentMs  = millis();
            _connectRetried = false;
            sendConnect(_targetMac);
            _dirty = true;
        }
        return false;
    }

    // Bottom scroll bar (y=442..490) when scrollable
    int maxScroll = (_contentHeight > kViewportH) ? (_contentHeight - kViewportH) : 0;
    if (maxScroll > 0 && ev.y >= 440) {
        if (hitRect(ev.x, ev.y, 18, 442, 120, 48)) {
            _scrollY -= 160;
            if (_scrollY < 0) _scrollY = 0;
            _dirty = true;
            return false;
        }
        if (hitRect(ev.x, ev.y, 272, 442, 120, 48)) {
            _scrollY += 160;
            if (_scrollY > maxScroll) _scrollY = maxScroll;
            _dirty = true;
            return false;
        }
        return false;
    }

    // Widget tap dispatch
    if (ev.y >= kViewportTop && ev.y < kViewportBot) {
        for (int i = 0; i < _widgetCount; ++i) {
            WidgetItem &w = _widgets[i];
            if (w.flags & WFLAG_DISABLED) continue;
            int sy = kViewportTop + w.y - _scrollY;
            if (sy + w.h <= kViewportTop || sy >= kViewportBot) continue;
            bool hitW = ((w.type == W_BUTTON || w.type == W_TOGGLE) && (w.flags & WFLAG_CIRCLE))
                            ? hitCircleWidget(ev.x, ev.y, w.x, sy, w.w, w.h)
                            : hitRect(ev.x, ev.y, w.x, sy, w.w, w.h);
            if (!hitW) continue;

            switch (w.type) {
                case W_BUTTON:
                    sendCtrlEvent(w.id, EV_PRESS, 1);
                    sendCtrlEvent(w.id, EV_RELEASE, 0);
                    sendCtrlEvent(w.id, EV_CLICK, 1);
                    _dirty = true;
                    return false;

                case W_TOGGLE:
                    w.value = (w.value == 0) ? 1 : 0;
                    sendCtrlEvent(w.id, EV_CHANGE, w.value);
                    _dirty = true;
                    return false;

                case W_SLIDER: {
                    int16_t step = (w.step > 0) ? w.step : 1;
                    if (hitRect(ev.x, ev.y, w.x, sy + 32, 52, w.h - 32)) {
                        int32_t nv = static_cast<int32_t>(w.value) - step;
                        if (nv < w.minVal) nv = w.minVal;
                        w.value = static_cast<int16_t>(nv);
                        sendCtrlEvent(w.id, EV_CHANGE, w.value);
                        _dirty = true;
                    } else if (hitRect(ev.x, ev.y, w.x + w.w - 52, sy + 32, 52, w.h - 32)) {
                        int32_t nv = static_cast<int32_t>(w.value) + step;
                        if (nv > w.maxVal) nv = w.maxVal;
                        w.value = static_cast<int16_t>(nv);
                        sendCtrlEvent(w.id, EV_CHANGE, w.value);
                        _dirty = true;
                    } else {
                        applySliderFromX(w, ev.x, true);
                    }
                    return false;
                }

                case W_DPAD: {
                    int16_t dir = dpadDirAtPoint(w, ev.x, ev.y);
                    if (dir >= 0) {
                        sendCtrlEvent(w.id, EV_DPAD, dir);
                        if (dir != DPAD_STOP) {
                            sendCtrlEvent(w.id, EV_DPAD, DPAD_STOP);
                        }
                        _dirty = true;
                    }
                    return false;
                }

                case W_INPUT:
                    _inputWidgetIdx = static_cast<int8_t>(i);
                    _kbPage         = KbPage::RU;
                    cgbEspCopyStr(_draft, sizeof(_draft), w.text);
                    _draftLen       = strlen(_draft);
                    _view           = View::KEYBOARD;
                    _dirty          = true;
                    return false;

                default:
                    return false;
            }
        }
    }
    return false;
}

bool EspApp::handleKeyboardTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        _view  = View::CONTROL;
        _dirty = true;
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    // BACK
    if (hitRect(ev.x, ev.y, 12, 12, 86, 50)) {
        _view  = View::CONTROL;
        _dirty = true;
        return false;
    }

    // SEND
    if (hitRect(ev.x, ev.y, 296, 12, 102, 50)) {
        if (_inputWidgetIdx >= 0 && _inputWidgetIdx < _widgetCount) {
            WidgetItem &w = _widgets[_inputWidgetIdx];
            cgbEspCopyStr(w.text, sizeof(w.text), _draft);
            sendCtrlEvent(w.id, EV_TEXT, static_cast<int16_t>(_draftLen), _draft);
        }
        _view  = View::CONTROL;
        _dirty = true;
        return false;
    }

    const char *(*grid)[11] = kKbRu;
    if (_kbPage == KbPage::LOWER)      grid = kKbLower;
    else if (_kbPage == KbPage::UPPER) grid = kKbUpper;
    else if (_kbPage == KbPage::SYM)   grid = kKbSym;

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
        utf8PopBack(_draft, _draftLen);
        _dirty = true;
        return false;
    }
    return false;
}

// =============================================================================
// Rendering (Strict Minimalist CGB Geometric Style)
// =============================================================================

void EspApp::render(Canvas &c, const ColorTheme &theme) {
    if (_remoteTorch) {
        c.clear(0xFFFF);
        c.drawTextCentered(c.width() / 2, c.height() - 34, "TAP TO EXIT TORCH", 2, 0x0000, 1);
        return;
    }

    switch (_view) {
        case View::DEVICES:  renderDevices(c, theme);  break;
        case View::CONTROL:  renderControl(c, theme);  break;
        case View::KEYBOARD: renderKeyboard(c, theme); break;
    }

    if (_toastUntilMs != 0 && _toastText[0] != '\0' && _view != View::KEYBOARD) {
        renderToast(c, theme);
    }
}

void EspApp::renderTopBar(Canvas &c, const ColorTheme &theme,
                          const char *title, const char *rightLabel,
                          bool rightBtn, bool rightActive) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 82);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    c.fillChamferRect(14, 14, 76, 44, 6, dark);
    c.drawChamferRect(14, 14, 76, 44, 6, 1, dim);
    c.drawTextCentered(52, 29, "ESC", 2, pri, 1);

    char tBuf[28];
    truncUtf8(tBuf, sizeof(tBuf), title, 11);
    c.drawTextCentered(198, 29, tBuf, 2, pri, 1);

    if (rightLabel && rightLabel[0]) {
        if (rightBtn) {
            c.fillChamferRect(298, 14, 98, 44, 6, rightActive ? pri : dark);
            c.drawChamferRect(298, 14, 98, 44, 6, 1, pri);
            c.drawTextCentered(347, 29, rightLabel, 2, rightActive ? 0x0000 : pri, 1);
        } else {
            c.drawTextRight(392, 29, rightLabel, 2, mid, 1);
        }
    }

    c.drawHLine(16, 68, 378, dim);
}

void EspApp::renderDevices(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 22);

    renderTopBar(c, theme, "ESP LINK", _scanning ? "SCAN.." : "SCAN", true, false);

    // Status strip
    int onlineCount = 0;
    for (int i = 0; i < _deviceCount; ++i) {
        if (_devices[i].online) ++onlineCount;
    }
    char leftSt[32], rightSt[24];
    snprintf(leftSt, sizeof(leftSt), "CH1 // %s", _watchName);
    snprintf(rightSt, sizeof(rightSt), "%d ONLINE", onlineCount);
    c.drawText(20, 82, leftSt, 2, dim, 1);
    c.drawTextRight(390, 82, rightSt, 2, onlineCount > 0 ? pri : dim, 1);

    // Sort: online+REQ -> online -> offline
    int order[MAX_DEVICES];
    int count = 0;
    for (int i = 0; i < _deviceCount; ++i) {
        if (_devices[i].online && (_devices[i].flags & DEV_FLAG_REQ_CONNECT)) order[count++] = i;
    }
    for (int i = 0; i < _deviceCount; ++i) {
        if (_devices[i].online && !(_devices[i].flags & DEV_FLAG_REQ_CONNECT)) order[count++] = i;
    }
    for (int i = 0; i < _deviceCount; ++i) {
        if (!_devices[i].online) order[count++] = i;
    }

    const int rowsPerPage = 4;
    const int totalPages  = (count > 0) ? ((count - 1) / rowsPerPage + 1) : 1;
    if (_devicePage >= totalPages) _devicePage = totalPages - 1;

    if (count == 0) {
        c.fillChamferRect(24, 154, 362, 166, 12, dark);
        c.drawChamferRect(24, 154, 362, 166, 12, 1, dim);
        c.drawTextCentered(205, 194, "NO ESP DEVICES FOUND", 2, pri, 1);
        c.drawTextCentered(205, 230, "POWER DEVICE ON CH 1", 2, mid, 1);
        c.drawTextCentered(205, 266, "TAP SCAN TO SEARCH", 1, dim, 2);
    } else {
        int startIdx = _devicePage * rowsPerPage;
        for (int r = 0; r < rowsPerPage; ++r) {
            int oi = startIdx + r;
            if (oi >= count) break;
            const DeviceInfo &d = _devices[order[oi]];
            int ry = 112 + r * 76;
            bool isReq = d.online && ((d.flags & DEV_FLAG_REQ_CONNECT) != 0);

            c.fillChamferRect(18, ry, 374, 68, 8, dark);
            c.drawChamferRect(18, ry, 374, 68, 8, isReq ? 2 : 1, d.online ? pri : dim);

            if (d.online) {
                c.fillCircle(36, ry + 34, 5, pri);
            } else {
                c.drawCircle(36, ry + 34, 5, dim);
            }

            char nBuf[32];
            truncUtf8(nBuf, sizeof(nBuf), d.name, 14);
            c.drawText(52, ry + 14, nBuf, 2, d.online ? pri : mid, 1);

            char dBuf[40];
            if (d.desc[0]) {
                truncUtf8(dBuf, sizeof(dBuf), d.desc, 22);
            } else {
                snprintf(dBuf, sizeof(dBuf), "%02X:%02X:%02X // %u WIDGETS",
                         d.mac[3], d.mac[4], d.mac[5], d.widgetCount);
            }
            c.drawText(52, ry + 42, dBuf, 1, dim, 1);

            if (isReq) {
                c.fillChamferRect(326, ry + 10, 56, 24, 4, pri);
                c.drawTextCentered(354, ry + 15, "REQ", 2, 0x0000, 1);
            }
            char sigBuf[16];
            if (d.online && d.hasRssi) {
                snprintf(sigBuf, sizeof(sigBuf), "%ddB", static_cast<int>(d.rssi));
            } else {
                snprintf(sigBuf, sizeof(sigBuf), d.online ? "ON" : "OFF");
            }
            c.drawTextRight(380, isReq ? (ry + 42) : (ry + 27), sigBuf, 2, d.online ? mid : dim, 1);
        }
    }

    // Bottom bar
    c.fillChamferRect(18, 432, 278, 54, 7, _scanning ? dark : pri);
    if (_scanning) {
        c.drawChamferRect(18, 432, 278, 54, 7, 1, pri);
        c.drawTextCentered(157, 452, "SCANNING CH1...", 2, pri, 1);
    } else {
        c.drawTextCentered(157, 452, "SCAN DEVICES", 2, 0x0000, 1);
    }

    char pgBuf[16];
    snprintf(pgBuf, sizeof(pgBuf), "%d/%d", _devicePage + 1, totalPages);
    c.fillChamferRect(306, 432, 86, 54, 7, dark);
    c.drawChamferRect(306, 432, 86, 54, 7, 1, dim);
    c.drawTextCentered(349, 452, pgBuf, 2, mid, 1);
}

void EspApp::renderControl(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 22);

    renderTopBar(c, theme, _targetName,
                 _allowWatchCmd ? "CMD:ON" : "CMD:OFF",
                 true, _allowWatchCmd);

    // Live link indicator dot next to title
    if (_targetOnline) {
        c.fillCircle(104, 36, 4, pri);
    } else {
        c.drawCircle(104, 36, 4, dim);
    }

    if (!_uiCommitted) {
        c.fillChamferRect(24, 150, 362, 120, 12, dark);
        c.drawChamferRect(24, 150, 362, 120, 12, 1, dim);
        c.drawTextCentered(205, 186, "WAITING FOR DEVICE UI...", 2, pri, 1);
        c.drawTextCentered(205, 224, _targetOnline ? "LINK ACTIVE (CH1)" : "LINK TIMEOUT", 2, dim, 1);

        c.fillChamferRect(115, 292, 180, 56, 8, pri);
        c.drawTextCentered(205, 312, "RETRY", 2, 0x0000, 1);
        return;
    }

    if (_widgetCount == 0) {
        c.drawChamferRect(24, 160, 362, 110, 10, 1, dim);
        c.drawTextCentered(205, 206, "DEVICE SENT 0 WIDGETS", 2, dim, 1);
        return;
    }

    // Draw all widgets overlapping viewport [kViewportTop..kViewportBot],
    // then cleanly mask top/bottom chrome so partial widgets clip crisply
    for (int i = 0; i < _widgetCount; ++i) {
        const WidgetItem &w = _widgets[i];
        int sy = kViewportTop + w.y - _scrollY;
        if (sy + w.h <= kViewportTop || sy >= kViewportBot) continue;
        renderWidget(c, theme, w, sy);
    }

    // Crisp viewport clip masks + chrome
    c.fillRect(0, 0, c.width(), kViewportTop - 2, 0x0000);
    renderTopBar(c, theme, _targetName,
                 _allowWatchCmd ? "CMD:ON" : "CMD:OFF",
                 true, _allowWatchCmd);
    if (_targetOnline) {
        c.fillCircle(104, 36, 4, pri);
    } else {
        c.drawCircle(104, 36, 4, dim);
    }

    c.fillRect(0, kViewportBot, c.width(), c.height() - kViewportBot, 0x0000);

    // Bottom scroll bar when content exceeds viewport
    int maxScroll = (_contentHeight > kViewportH) ? (_contentHeight - kViewportH) : 0;
    if (maxScroll > 0) {
        c.drawHLine(16, 437, 378, dim);

        c.fillChamferRect(18, 444, 120, 44, 6, dark);
        c.drawChamferRect(18, 444, 120, 44, 6, 1, (_scrollY > 0) ? pri : dim);
        c.drawTextCentered(78, 459, "UP", 2, (_scrollY > 0) ? pri : dim, 1);

        int pct = (maxScroll > 0) ? ((_scrollY * 100) / maxScroll) : 0;
        char scBuf[16];
        snprintf(scBuf, sizeof(scBuf), "%d%%", pct);
        c.drawTextCentered(205, 459, scBuf, 2, mid, 1);

        c.fillChamferRect(272, 444, 120, 44, 6, dark);
        c.drawChamferRect(272, 444, 120, 44, 6, 1, (_scrollY < maxScroll) ? pri : dim);
        c.drawTextCentered(332, 459, "DOWN", 2, (_scrollY < maxScroll) ? pri : dim, 1);
    } else if (!_targetOnline) {
        c.drawTextCentered(205, 458, "DEVICE OFFLINE", 2, dim, 1);
    }
}

void EspApp::renderWidget(Canvas &c, const ColorTheme &theme, const WidgetItem &w, int sy) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);
    const uint16_t faint = Canvas::rgbScaled(theme.primary, 42);

    const bool disabled = (w.flags & WFLAG_DISABLED) != 0;
    const bool accent   = (w.flags & WFLAG_ACCENT) != 0;
    const bool isCircle = (w.flags & WFLAG_CIRCLE) != 0;
    const bool hasColor = (w.flags & WFLAG_COLOR) != 0 &&
                          (w.type == W_BUTTON || w.type == W_TOGGLE);

    const Rgb8 baseRgb   = hasColor ? rgb565ToRgb8(static_cast<uint16_t>(w.minVal)) : theme.primary;
    const uint16_t wPri  = Canvas::rgb(baseRgb);
    const uint16_t wMid  = Canvas::rgbScaled(baseRgb, 165);
    const uint16_t wDim  = Canvas::rgbScaled(baseRgb, 82);
    const uint16_t wDark = Canvas::rgbScaled(baseRgb, 28);
    const uint16_t wFaint = Canvas::rgbScaled(baseRgb, 48);
    const uint16_t wOnTxt = hasColor ? contrastTextColor(baseRgb) : 0x0000;

    const uint16_t fg   = disabled ? dim : pri;
    const uint16_t brd  = disabled ? dim : (accent ? pri : mid);
    const uint16_t wFg  = disabled ? dim : wPri;
    const uint16_t wBrd = disabled ? dim : (accent ? wPri : wMid);

    char lbl[32];
    int maxChars = (w.w < 220) ? 11 : 18;
    truncUtf8(lbl, sizeof(lbl), w.label[0] ? w.label : "WIDGET", maxChars);

    switch (w.type) {
        case W_BUTTON: {
            bool pressed = (_heldBtnIdx >= 0 && _heldBtnIdx < _widgetCount &&
                            _widgets[_heldBtnIdx].id == w.id);
            bool inv = !disabled && (pressed || accent);
            if (isCircle) {
                int cx = w.x + w.w / 2;
                int cy = sy + w.h / 2;
                int r  = ((w.w < w.h) ? w.w : w.h) / 2 - 8;
                char cLbl[24];
                truncUtf8(cLbl, sizeof(cLbl), lbl, (r >= 80) ? 11 : 8);

                if (inv) {
                    c.drawCircle(cx, cy, r + 3, wMid);
                    c.fillCircle(cx, cy, r, wPri);
                    c.drawCircle(cx, cy, r - 4, wOnTxt);
                    c.drawTextCentered(cx, cy - 7, cLbl, 2, wOnTxt, 1);
                } else {
                    c.fillCircle(cx, cy, r, wFg);
                    c.fillCircle(cx, cy, r - 4, wDark);
                    c.drawCircle(cx, cy, r - 9, disabled ? dim : wDim);
                    c.drawTextCentered(cx, cy - 7, cLbl, 2, wFg, 1);
                }
            } else {
                c.fillChamferRect(w.x, sy, w.w, w.h, 8, inv ? wPri : wDark);
                c.drawChamferRect(w.x, sy, w.w, w.h, 8, pressed ? 2 : 1, inv ? wPri : wBrd);
                c.drawTextCentered(w.x + w.w / 2, sy + (w.h / 2) - 7, lbl, 2, inv ? wOnTxt : wFg, 1);
            }
            break;
        }

        case W_TOGGLE: {
            bool on = (w.value != 0);
            if (isCircle) {
                int cx = w.x + w.w / 2;
                int cy = sy + w.h / 2;
                int r  = ((w.w < w.h) ? w.w : w.h) / 2 - 8;
                char cLbl[24];
                truncUtf8(cLbl, sizeof(cLbl), lbl, (r >= 80) ? 11 : 8);
                int stateScale = (r >= 80) ? 3 : 2;

                if (on && !disabled) {
                    c.drawCircle(cx, cy, r + 3, wMid);
                    c.fillCircle(cx, cy, r, wPri);
                    c.drawCircle(cx, cy, r - 4, wOnTxt);
                    c.drawTextCentered(cx, cy - 22, cLbl, 2, wOnTxt, 1);
                    c.drawTextCentered(cx, cy + 4, "ON", stateScale, wOnTxt, 1);
                } else {
                    c.fillCircle(cx, cy, r, wFg);
                    c.fillCircle(cx, cy, r - 4, wDark);
                    c.drawCircle(cx, cy, r - 9, disabled ? dim : wDim);
                    c.drawTextCentered(cx, cy - 22, cLbl, 2, wFg, 1);
                    c.drawTextCentered(cx, cy + 4, "OFF", stateScale, disabled ? dim : wMid, 1);
                }
            } else {
                c.fillChamferRect(w.x, sy, w.w, w.h, 8, wDark);
                c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, on ? wPri : (hasColor ? wDim : dim));

                if (w.w < 220) {
                    // Compact half-width toggle
                    truncUtf8(lbl, sizeof(lbl), w.label, 8);
                    c.drawText(w.x + 12, sy + 24, lbl, 2, wFg, 1);
                    c.fillChamferRect(w.x + w.w - 58, sy + 14, 48, 34, 6, on ? wPri : wFaint);
                    c.drawChamferRect(w.x + w.w - 58, sy + 14, 48, 34, 6, 1, on ? wPri : wDim);
                    c.drawTextCentered(w.x + w.w - 34, sy + 24, on ? "ON" : "OFF", 2, on ? wOnTxt : wMid, 1);
                } else {
                    c.drawText(w.x + 16, sy + 24, lbl, 2, wFg, 1);
                    c.fillChamferRect(w.x + w.w - 86, sy + 12, 72, 38, 7, on ? wPri : wFaint);
                    c.drawChamferRect(w.x + w.w - 86, sy + 12, 72, 38, 7, 1, on ? wPri : wDim);
                    c.drawTextCentered(w.x + w.w - 50, sy + 24, on ? "ON" : "OFF", 2, on ? wOnTxt : wMid, 1);
                }
            }
            break;
        }

        case W_SLIDER: {
            c.fillChamferRect(w.x, sy, w.w, w.h, 8, dark);
            c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, brd);

            c.drawText(w.x + 14, sy + 10, lbl, 2, fg, 1);
            char vBuf[20];
            snprintf(vBuf, sizeof(vBuf), "%d", static_cast<int>(w.value));
            c.drawTextRight(w.x + w.w - 14, sy + 10, vBuf, 2, pri, 1);

            // '-' button
            c.fillChamferRect(w.x + 10, sy + 36, 40, 38, 6, faint);
            c.drawChamferRect(w.x + 10, sy + 36, 40, 38, 6, 1, dim);
            c.drawTextCentered(w.x + 30, sy + 47, "-", 2, fg, 1);

            // '+' button
            c.fillChamferRect(w.x + w.w - 50, sy + 36, 40, 38, 6, faint);
            c.drawChamferRect(w.x + w.w - 50, sy + 36, 40, 38, 6, 1, dim);
            c.drawTextCentered(w.x + w.w - 30, sy + 47, "+", 2, fg, 1);

            // Track bar
            int tx = w.x + 58;
            int ty = sy + 44;
            int tw = w.w - 116;
            int th = 22;
            c.fillChamferRect(tx, ty, tw, th, 5, faint);
            c.drawChamferRect(tx, ty, tw, th, 5, 1, dim);

            int32_t span = static_cast<int32_t>(w.maxVal) - static_cast<int32_t>(w.minVal);
            int fillW = 0;
            if (span > 0) {
                int32_t clamped = w.value;
                if (clamped < w.minVal) clamped = w.minVal;
                if (clamped > w.maxVal) clamped = w.maxVal;
                fillW = static_cast<int>(((clamped - w.minVal) * (tw - 6)) / span);
            }
            if (fillW < 4 && w.value > w.minVal) fillW = 4;
            if (fillW > 0) {
                c.fillChamferRect(tx + 3, ty + 3, fillW, th - 6, 3, fg);
            }
            break;
        }

        case W_VALUE: {
            c.fillChamferRect(w.x, sy, w.w, w.h, 8, dark);
            c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, accent ? pri : dim);
            c.fillRect(w.x + 8, sy + 12, 4, w.h - 24, fg);

            c.drawText(w.x + 20, sy + 11, lbl, 1, mid, 1);

            char valStr[36];
            if (w.text[0] != '\0') {
                truncUtf8(valStr, sizeof(valStr), w.text, (w.w < 220) ? 10 : 20);
            } else {
                snprintf(valStr, sizeof(valStr), "%d", static_cast<int>(w.value));
            }
            c.drawText(w.x + 20, sy + 32, valStr, 2, fg, 1);
            break;
        }

        case W_DPAD: {
            c.fillChamferRect(w.x, sy, w.w, w.h, 10, dark);
            c.drawChamferRect(w.x, sy, w.w, w.h, 10, 1, brd);
            c.drawText(w.x + 14, sy + 10, lbl, 1, mid, 1);

            bool activePad = (_heldDpadIdx >= 0 && _heldDpadIdx < _widgetCount &&
                              _widgets[_heldDpadIdx].id == w.id);
            int16_t actDir = activePad ? _heldDpadDir : -1;

            int cx = w.x + w.w / 2;
            int cy = sy + 26 + (w.h - 32) / 2;

            auto drawPadKey = [&](int kx, int ky, int kw, int kh, const char *txt, bool sel) {
                c.fillChamferRect(kx, ky, kw, kh, 6, sel ? pri : faint);
                c.drawChamferRect(kx, ky, kw, kh, 6, 1, sel ? pri : mid);
                c.drawTextCentered(kx + kw / 2, ky + (kh / 2) - 7, txt, 2, sel ? 0x0000 : pri, 1);
            };

            // UP, DOWN, LEFT, RIGHT, CENTER
            drawPadKey(cx - 42, cy - 78, 84, 48, "UP",   actDir == DPAD_UP);
            drawPadKey(cx - 42, cy + 30, 84, 48, "DN",   actDir == DPAD_DOWN);
            drawPadKey(cx - 130, cy - 26, 86, 52, "LT",  actDir == DPAD_LEFT);
            drawPadKey(cx + 44,  cy - 26, 86, 52, "RT",  actDir == DPAD_RIGHT);
            drawPadKey(cx - 34,  cy - 22, 68, 44, "OK",  actDir == DPAD_CENTER);
            break;
        }

        case W_INPUT: {
            c.fillChamferRect(w.x, sy, w.w, w.h, 8, dark);
            c.drawChamferRect(w.x, sy, w.w, w.h, 8, 1, brd);
            c.drawText(w.x + 14, sy + 10, lbl, 1, mid, 1);

            char tBuf[36];
            if (w.text[0] != '\0') {
                truncUtf8(tBuf, sizeof(tBuf), w.text, (w.w < 220) ? 9 : 18);
            } else {
                snprintf(tBuf, sizeof(tBuf), "TAP TO TYPE...");
            }
            c.drawText(w.x + 14, sy + 32, tBuf, 2, w.text[0] ? fg : dim, 1);
            c.drawTextRight(w.x + w.w - 12, sy + 32, ">", 2, mid, 1);
            break;
        }

        default:
            break;
    }
}

void EspApp::renderKeyboard(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 160);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 78);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 26);

    c.fillChamferRect(12, 12, 84, 46, 6, dark);
    c.drawChamferRect(12, 12, 84, 46, 6, 1, dim);
    c.drawTextCentered(54, 28, "BACK", 2, pri, 1);

    const char *hdr = "INPUT";
    if (_inputWidgetIdx >= 0 && _inputWidgetIdx < _widgetCount && _widgets[_inputWidgetIdx].label[0]) {
        hdr = _widgets[_inputWidgetIdx].label;
    }
    char hBuf[24];
    truncUtf8(hBuf, sizeof(hBuf), hdr, 10);
    c.drawTextCentered(198, 28, hBuf, 2, pri, 1);

    c.fillChamferRect(298, 12, 100, 46, 6, pri);
    c.drawTextCentered(348, 28, "SEND", 2, 0x0000, 1);

    c.fillChamferRect(14, 70, 382, 134, 8, dark);
    c.drawChamferRect(14, 70, 382, 134, 8, 1, pri);

    char lines[3][64] = {};
    int curL = 0, col = 0;
    size_t bi = 0;
    for (size_t i = 0; i < _draftLen;) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(_draft[i]));
        if (i + cl > _draftLen) cl = _draftLen - i;
        if (col >= 26 || bi + cl >= sizeof(lines[0]) - 2) {
            lines[curL][bi] = '\0';
            if (curL < 2) ++curL;
            col = 0;
            bi = 0;
        }
        memcpy(lines[curL] + bi, _draft + i, cl);
        bi += cl;
        i += cl;
        ++col;
    }
    if (bi + 1 < sizeof(lines[0])) lines[curL][bi++] = '_';
    lines[curL][bi] = '\0';

    for (int l = 0; l <= curL && l < 3; ++l) {
        c.drawText(26, 92 + l * 32, lines[l], 2, pri, 1);
    }

    const char *(*grid)[11] = kKbRu;
    const char *modeLabel   = "АБВ";
    if (_kbPage == KbPage::LOWER)      { grid = kKbLower; modeLabel = "abc"; }
    else if (_kbPage == KbPage::UPPER) { grid = kKbUpper; modeLabel = "ABC"; }
    else if (_kbPage == KbPage::SYM)   { grid = kKbSym;   modeLabel = "123"; }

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

void EspApp::renderToast(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri = Canvas::rgb(theme.primary);
    c.fillChamferRect(16, 428, 378, 56, 8, pri);
    c.drawChamferRect(16, 428, 378, 56, 8, 2, 0x0000);

    char tBuf[44];
    truncUtf8(tBuf, sizeof(tBuf), _toastText, 24);
    c.drawTextCentered(205, 449, tBuf, 2, 0x0000, 1);
}

// =============================================================================
// Serial Self-Test (`ESPTEST`)
// =============================================================================

void EspApp::runSelfTest(HardwareManager &hw, ThemeManager &themes) {
    Serial.println("=== ESP-LINK PROTOCOL & ENGINE SELF-TEST START ===");
    Serial.printf("[TEST] sizeof(CgbEspPacket)=%u (<=220/250) hdr=%u hello=%u widget=%u ev=%u state=%u cmd=%u info=%u: %s\n",
                  static_cast<unsigned>(sizeof(CgbEspPacket)),
                  static_cast<unsigned>(sizeof(CgbEspHeader)),
                  static_cast<unsigned>(sizeof(CgbEspDevHelloPkt)),
                  static_cast<unsigned>(sizeof(CgbEspUiWidgetPkt)),
                  static_cast<unsigned>(sizeof(CgbEspCtrlEventPkt)),
                  static_cast<unsigned>(sizeof(CgbEspUiStatePkt)),
                  static_cast<unsigned>(sizeof(CgbEspWatchCmdPkt)),
                  static_cast<unsigned>(sizeof(CgbEspWatchInfoPkt)),
                  (sizeof(CgbEspPacket) <= 220) ? "OK" : "FAIL");

    const bool wasActive = _radioActive;
    bool initOk = startEspNow();
    Serial.printf("[TEST] ESP-NOW init CH%u: %s | Watch=%s\n",
                  CGB_ESP_CHANNEL, initOk ? "OK" : "FAIL", _watchName);

    bool scanOk = false;
    bool simOk  = false;
    bool byeOk  = false;

    if (initOk) {
        scanOk = sendWatchScan(hw);
        Serial.printf("[TEST] Broadcast ESP_PKT_WATCH_SCAN: %s\n", scanOk ? "OK (ESP_OK)" : "FAIL");

        // Simulate full device handshake + all 6 widget types + state update + watch commands
        const uint8_t simMac[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02};
        bool wakeReq = false;

        // 1. DEV_HELLO with REQ_CONNECT
        RxItem rx = {};
        memcpy(rx.mac, simMac, 6);
        rx.rssi = -48;
        rx.hasRssi = true;
        cgbEspInitHeader(rx.pkt.hello.hdr, ESP_PKT_DEV_HELLO, 1);
        rx.pkt.hello.flags       = DEV_FLAG_REQ_CONNECT;
        rx.pkt.hello.caps        = DEV_CAP_WATCH_CMD;
        rx.pkt.hello.widgetCount = 6;
        cgbEspCopyStr(rx.pkt.hello.devName, sizeof(rx.pkt.hello.devName), "SIM-ROVER");
        cgbEspCopyStr(rx.pkt.hello.devDesc, sizeof(rx.pkt.hello.devDesc), "SELF TEST DEV");
        processRxItem(rx, hw, themes, wakeReq);

        int dIdx = findDeviceByMac(simMac);
        bool helloOk = (dIdx >= 0 && _devices[dIdx].online &&
                        (_devices[dIdx].flags & DEV_FLAG_REQ_CONNECT) != 0);

        // 2. Connect to simulated device
        if (helloOk) connectToDevice(dIdx);

        // 3. UI_CLEAR
        memset(&rx.pkt, 0, sizeof(rx.pkt));
        cgbEspInitHeader(rx.pkt.uiClear.hdr, ESP_PKT_UI_CLEAR, 2);
        rx.pkt.uiClear.totalWidgets = 6;
        processRxItem(rx, hw, themes, wakeReq);

        // 4. All 6 widget types
        const CgbEspWidgetType types[6] = {W_BUTTON, W_TOGGLE, W_SLIDER, W_VALUE, W_DPAD, W_INPUT};
        const char *labels[6] = {"BTN", "LED", "SPEED", "TEMP", "DRIVE", "CMD"};
        for (int i = 0; i < 6; ++i) {
            memset(&rx.pkt, 0, sizeof(rx.pkt));
            cgbEspInitHeader(rx.pkt.uiWidget.hdr, ESP_PKT_UI_WIDGET, static_cast<uint16_t>(3 + i));
            rx.pkt.uiWidget.id     = static_cast<uint8_t>(i);
            rx.pkt.uiWidget.type   = static_cast<uint8_t>(types[i]);
            rx.pkt.uiWidget.flags  = (i == 1) ? static_cast<uint8_t>(WFLAG_HALF_WIDTH | WFLAG_CIRCLE | WFLAG_COLOR)
                                              : ((i < 2) ? WFLAG_HALF_WIDTH : WFLAG_NONE);
            rx.pkt.uiWidget.minVal = (i == 1) ? static_cast<int16_t>(0x1C9F) : 0;
            rx.pkt.uiWidget.maxVal = 100;
            rx.pkt.uiWidget.step   = 5;
            rx.pkt.uiWidget.value  = (i == 2) ? 50 : 0;
            cgbEspCopyStr(rx.pkt.uiWidget.label, sizeof(rx.pkt.uiWidget.label), labels[i]);
            if (i == 3) cgbEspCopyStr(rx.pkt.uiWidget.text, sizeof(rx.pkt.uiWidget.text), "24.5 C");
            if (i == 5) cgbEspCopyStr(rx.pkt.uiWidget.text, sizeof(rx.pkt.uiWidget.text), "HELLO");
            processRxItem(rx, hw, themes, wakeReq);
        }

        // 5. UI_COMMIT
        memset(&rx.pkt, 0, sizeof(rx.pkt));
        cgbEspInitHeader(rx.pkt.uiCommit.hdr, ESP_PKT_UI_COMMIT, 9);
        rx.pkt.uiCommit.widgetCount = 6;
        processRxItem(rx, hw, themes, wakeReq);
        bool uiOk = (_uiCommitted && _widgetCount == 6 && _contentHeight > 0);

        // 6. UI_STATE live update on W_VALUE (id=3)
        memset(&rx.pkt, 0, sizeof(rx.pkt));
        cgbEspInitHeader(rx.pkt.uiState.hdr, ESP_PKT_UI_STATE, 10);
        rx.pkt.uiState.widgetId = 3;
        rx.pkt.uiState.mask     = STATE_UPD_TEXT;
        cgbEspCopyStr(rx.pkt.uiState.text, sizeof(rx.pkt.uiState.text), "25.1 C");
        processRxItem(rx, hw, themes, wakeReq);
        bool stateOk = (strcmp(_widgets[3].text, "25.1 C") == 0);

        // 7. WATCH_CMD: WCMD_TOAST + WCMD_GET_INFO
        bool prevAllow = _allowWatchCmd;
        _allowWatchCmd = true;
        memset(&rx.pkt, 0, sizeof(rx.pkt));
        cgbEspInitHeader(rx.pkt.watchCmd.hdr, ESP_PKT_WATCH_CMD, 11);
        rx.pkt.watchCmd.cmd   = WCMD_TOAST;
        rx.pkt.watchCmd.param = 2000;
        cgbEspCopyStr(rx.pkt.watchCmd.text, sizeof(rx.pkt.watchCmd.text), "HELLO WATCH");
        processRxItem(rx, hw, themes, wakeReq);
        bool toastOk = (_toastUntilMs != 0 && strcmp(_toastText, "HELLO WATCH") == 0);

        memset(&rx.pkt, 0, sizeof(rx.pkt));
        cgbEspInitHeader(rx.pkt.watchCmd.hdr, ESP_PKT_WATCH_CMD, 12);
        rx.pkt.watchCmd.cmd = WCMD_GET_INFO;
        processRxItem(rx, hw, themes, wakeReq);
        _allowWatchCmd = prevAllow;

        simOk = helloOk && uiOk && stateOk && toastOk;
        Serial.printf("[TEST] Protocol Sim: HELLO=%s UI(6)=%s STATE=%s TOAST=%s\n",
                      helloOk ? "OK" : "FAIL",
                      uiOk ? "OK" : "FAIL",
                      stateOk ? "OK" : "FAIL",
                      toastOk ? "OK" : "FAIL");

        // 8. Clean BYE + remove simulated peer/device so watch stays spotless
        CgbEspByePkt bye = {};
        cgbEspInitHeader(bye.hdr, ESP_PKT_BYE, ++_txSeq);
        byeOk = sendRaw(CGB_ESP_BCAST_MAC, &bye, sizeof(bye));
        Serial.printf("[TEST] Broadcast ESP_PKT_BYE: %s\n", byeOk ? "OK (ESP_OK)" : "FAIL");

        // Clean up simulated state
        disconnectCurrent(false);
        clearUiWidgets();
        if (dIdx >= 0 && dIdx < _deviceCount) {
            for (int i = dIdx; i + 1 < _deviceCount; ++i) {
                _devices[i] = _devices[i + 1];
            }
            --_deviceCount;
        }
        _toastUntilMs = 0;
        _toastText[0] = '\0';
        delay(20);
    }

    if (!wasActive) {
        stopEspNow();
    }
    bool offOk = (wasActive || !_radioActive);
    Serial.printf("[TEST] ESP-NOW deinit + WIFI_OFF: %s (active=%d)\n",
                  offOk ? "OK" : "FAIL", _radioActive ? 1 : 0);

    bool overall = (sizeof(CgbEspPacket) <= 220) && initOk && scanOk && simOk && byeOk && offOk;
    Serial.printf("[TEST] OVERALL: %s\n", overall ? "PASS" : "FAIL");
    Serial.println("=== ESP-LINK PROTOCOL & ENGINE SELF-TEST DONE ===");
}
