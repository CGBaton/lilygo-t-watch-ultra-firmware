#pragma once

// =============================================================================
// CgbEspDevice.h — Single-header DIY Device SDK for CGB Watch ESP-LINK
// Compatible with ESP32, ESP32-S3, ESP32-C3 (Arduino-ESP32 2.x & 3.x) & ESP8266
// Requires CgbEspProto.h in the same folder.
// =============================================================================

#include <Arduino.h>
#include "CgbEspProto.h"

#if defined(ESP32)
  #include <WiFi.h>
  #include <esp_idf_version.h>
  #include <esp_now.h>
  #include <esp_wifi.h>
#elif defined(ESP8266)
  #include <ESP8266WiFi.h>
  extern "C" {
    #include <espnow.h>
    #include <user_interface.h>
  }
#else
  #error "CgbEspDevice.h supports ESP32 / ESP32-S3 / ESP32-C3 / ESP8266"
#endif

class CgbEspDevice {
public:
    typedef void (*EventCallback)(uint8_t id, uint8_t event, int16_t value, const char *text);
    typedef void (*WatchInfoCallback)(const CgbEspWatchInfoPkt &info);
    typedef void (*ConnectCallback)(bool connected);

    bool begin(const char *devName, const char *devDesc = "", bool autoRequestConnect = false) {
        cgbEspCopyStr(_devName, sizeof(_devName), devName ? devName : "ESP-DEV");
        cgbEspCopyStr(_devDesc, sizeof(_devDesc), devDesc ? devDesc : "");
        _reqConnect = autoRequestConnect;
        _connected  = false;
        _rxHead = _rxTail = 0;

        WiFi.persistent(false);
        WiFi.mode(WIFI_STA);
        WiFi.disconnect();

#if defined(ESP32)
        WiFi.setSleep(false);
        esp_wifi_set_promiscuous(true);
        esp_wifi_set_channel(CGB_ESP_CHANNEL, WIFI_SECOND_CHAN_NONE);
        esp_wifi_set_promiscuous(false);

        esp_now_deinit();
        if (esp_now_init() != ESP_OK) return false;

        s_instance() = this;
  #if ESP_IDF_VERSION_MAJOR >= 5
        esp_now_register_recv_cb(onRecvV5);
  #else
        esp_now_register_recv_cb(onRecvV4);
  #endif
        addPeerRaw(CGB_ESP_BCAST_MAC);
#elif defined(ESP8266)
        wifi_set_channel(CGB_ESP_CHANNEL);
        if (esp_now_init() != 0) return false;
        esp_now_set_self_role(ESP_NOW_ROLE_COMBO);
        s_instance() = this;
        esp_now_register_recv_cb(onRecv8266);
        esp_now_add_peer(const_cast<uint8_t *>(CGB_ESP_BCAST_MAC), ESP_NOW_ROLE_COMBO, CGB_ESP_CHANNEL, nullptr, 0);
#endif
        _ready = true;
        _lastHelloMs = 0;
        sendHello(CGB_ESP_BCAST_MAC);
        return true;
    }

    void requestConnect(bool enable = true) {
        _reqConnect = enable;
        if (_ready) {
            sendHello(CGB_ESP_BCAST_MAC);
            _lastHelloMs = millis();
        }
    }

    void clearWidgets() { _widgetCount = 0; }

    int8_t addButton(uint8_t id, const char *label, uint8_t flags = WFLAG_NONE) {
        return addWidgetRaw(id, W_BUTTON, flags, 0, 1, 1, 0, label, "");
    }

    int8_t addCircleButton(uint8_t id, const char *label, uint16_t color565 = 0, uint8_t flags = WFLAG_NONE) {
        uint8_t f = static_cast<uint8_t>(flags | WFLAG_CIRCLE | (color565 ? WFLAG_COLOR : 0));
        return addWidgetRaw(id, W_BUTTON, f, static_cast<int16_t>(color565), 1, 1, 0, label, "");
    }

    int8_t addToggle(uint8_t id, const char *label, bool initial = false, uint8_t flags = WFLAG_NONE) {
        return addWidgetRaw(id, W_TOGGLE, flags, 0, 1, 1, initial ? 1 : 0, label, "");
    }

    int8_t addCircleToggle(uint8_t id, const char *label, bool initial = false,
                           uint16_t color565 = 0, uint8_t flags = WFLAG_NONE) {
        uint8_t f = static_cast<uint8_t>(flags | WFLAG_CIRCLE | (color565 ? WFLAG_COLOR : 0));
        return addWidgetRaw(id, W_TOGGLE, f, static_cast<int16_t>(color565), 1, 1, initial ? 1 : 0, label, "");
    }

    bool setWidgetColor(uint8_t id, uint16_t color565) {
        int idx = findWidget(id);
        if (idx < 0) return false;
        _widgets[idx].minVal = static_cast<int16_t>(color565);
        _widgets[idx].flags  = static_cast<uint8_t>(_widgets[idx].flags | WFLAG_COLOR);
        return true;
    }

    int8_t addSlider(uint8_t id, const char *label, int16_t minVal, int16_t maxVal,
                     int16_t step, int16_t initial, uint8_t flags = WFLAG_NONE) {
        return addWidgetRaw(id, W_SLIDER, flags, minVal, maxVal, (step > 0) ? step : 1, initial, label, "");
    }

    int8_t addValue(uint8_t id, const char *label, const char *text, uint8_t flags = WFLAG_NONE) {
        return addWidgetRaw(id, W_VALUE, flags, 0, 0, 0, 0, label, text);
    }

    int8_t addDpad(uint8_t id, const char *label, uint8_t flags = WFLAG_NONE) {
        return addWidgetRaw(id, W_DPAD, flags, 0, 4, 1, 0, label, "");
    }

    int8_t addInput(uint8_t id, const char *label, const char *initialText = "", uint8_t flags = WFLAG_NONE) {
        return addWidgetRaw(id, W_INPUT, flags, 0, 0, 0, 0, label, initialText);
    }

    bool pushUi() {
        if (!_ready || !_connected) return false;
        CgbEspUiClearPkt clr = {};
        cgbEspInitHeader(clr.hdr, ESP_PKT_UI_CLEAR, ++_txSeq);
        clr.totalWidgets = _widgetCount;
        sendRaw(_watchMac, &clr, sizeof(clr));
        delay(6);

        for (uint8_t i = 0; i < _widgetCount; ++i) {
            CgbEspUiWidgetPkt w = _widgets[i];
            cgbEspInitHeader(w.hdr, ESP_PKT_UI_WIDGET, ++_txSeq);
            sendRaw(_watchMac, &w, sizeof(w));
            delay(6);
        }

        CgbEspUiCommitPkt com = {};
        cgbEspInitHeader(com.hdr, ESP_PKT_UI_COMMIT, ++_txSeq);
        com.widgetCount = _widgetCount;
        return sendRaw(_watchMac, &com, sizeof(com));
    }

    bool updateValue(uint8_t id, int16_t value, const char *text = nullptr) {
        int idx = findWidget(id);
        if (idx >= 0) {
            _widgets[idx].value = value;
            if (text) cgbEspCopyStr(_widgets[idx].text, sizeof(_widgets[idx].text), text);
        }
        if (!_ready || !_connected) return false;
        CgbEspUiStatePkt st = {};
        cgbEspInitHeader(st.hdr, ESP_PKT_UI_STATE, ++_txSeq);
        st.widgetId = id;
        st.mask     = STATE_UPD_VALUE | (text ? STATE_UPD_TEXT : 0);
        st.value    = value;
        if (text) cgbEspCopyStr(st.text, sizeof(st.text), text);
        return sendRaw(_watchMac, &st, sizeof(st));
    }

    bool updateText(uint8_t id, const char *text) {
        int idx = findWidget(id);
        if (idx >= 0 && text) {
            cgbEspCopyStr(_widgets[idx].text, sizeof(_widgets[idx].text), text);
        }
        if (!_ready || !_connected) return false;
        CgbEspUiStatePkt st = {};
        cgbEspInitHeader(st.hdr, ESP_PKT_UI_STATE, ++_txSeq);
        st.widgetId = id;
        st.mask     = STATE_UPD_TEXT;
        cgbEspCopyStr(st.text, sizeof(st.text), text ? text : "");
        return sendRaw(_watchMac, &st, sizeof(st));
    }

    // Bidirectional Watch Control Commands (accepted by watch when CMD:ON)
    bool sendToast(const char *utf8Msg, uint16_t durationMs = 3000) {
        return sendWatchCmd(WCMD_TOAST, static_cast<int16_t>(durationMs), utf8Msg);
    }
    bool vibrateWatch(uint8_t effect = 47)   { return sendWatchCmd(WCMD_VIBRATE, effect, nullptr); }
    bool setWatchBrightness(uint8_t level)   { return sendWatchCmd(WCMD_BRIGHTNESS, level, nullptr); }
    bool setWatchTorch(bool on)              { return sendWatchCmd(WCMD_TORCH, on ? 1 : 0, nullptr); }
    bool wakeWatch()                         { return sendWatchCmd(WCMD_WAKE, 0, nullptr); }
    bool setWatchTheme(uint8_t themeIdx)     { return sendWatchCmd(WCMD_THEME, themeIdx, nullptr); }
    bool requestWatchInfo()                  { return sendWatchCmd(WCMD_GET_INFO, 0, nullptr); }
    bool disconnectWatch() {
        bool ok = sendWatchCmd(WCMD_DISCONNECT, 0, nullptr);
        setConnectedState(false);
        return ok;
    }

    void onEvent(EventCallback cb)         { _onEvent = cb; }
    void onWatchInfo(WatchInfoCallback cb) { _onWatchInfo = cb; }
    void onConnect(ConnectCallback cb)     { _onConnect = cb; }

    bool isConnected() const        { return _connected; }
    const uint8_t *watchMac() const { return _watchMac; }

    void loop() {
        if (!_ready) return;

        RxItem item;
        while (popRx(item)) {
            handlePacket(item.mac, item.pkt);
        }

        const uint32_t now = millis();
        if (!_connected) {
            uint32_t period = _reqConnect ? 1200u : 2000u;
            if (now - _lastHelloMs >= period) {
                _lastHelloMs = now;
                sendHello(CGB_ESP_BCAST_MAC);
            }
        } else {
            if (now - _lastHbTxMs >= 2500u) {
                _lastHbTxMs = now;
                CgbEspHeartbeatPkt hb = {};
                cgbEspInitHeader(hb.hdr, ESP_PKT_HEARTBEAT, ++_txSeq);
                hb.role = 2; // Device
                sendRaw(_watchMac, &hb, sizeof(hb));
            }
            if (now - _lastWatchRxMs >= 8000u) {
                setConnectedState(false);
            }
        }
    }

private:
    static constexpr int RX_Q_SIZE = 12;

    struct RxItem {
        uint8_t      mac[6];
        CgbEspPacket pkt;
    };

    static CgbEspDevice *&s_instance() {
        static CgbEspDevice *inst = nullptr;
        return inst;
    }

#if defined(ESP32)
    portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
  #if ESP_IDF_VERSION_MAJOR >= 5
    static void onRecvV5(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
        if (info && s_instance()) s_instance()->pushRx(info->src_addr, data, len);
    }
  #else
    static void onRecvV4(const uint8_t *mac, const uint8_t *data, int len) {
        if (s_instance()) s_instance()->pushRx(mac, data, len);
    }
  #endif
#elif defined(ESP8266)
    static void onRecv8266(uint8_t *mac, uint8_t *data, uint8_t len) {
        if (s_instance()) s_instance()->pushRx(mac, data, len);
    }
#endif

    void pushRx(const uint8_t *mac, const uint8_t *data, int len) {
        if (!mac || !cgbEspValidatePacket(data, len)) return;
#if defined(ESP32)
        portENTER_CRITICAL_ISR(&_mux);
#else
        noInterrupts();
#endif
        int next = (_rxHead + 1) % RX_Q_SIZE;
        if (next != _rxTail) {
            memcpy(_rxQ[_rxHead].mac, mac, 6);
            memset(&_rxQ[_rxHead].pkt, 0, sizeof(CgbEspPacket));
            memcpy(&_rxQ[_rxHead].pkt, data, static_cast<size_t>(len));
            _rxHead = next;
        }
#if defined(ESP32)
        portEXIT_CRITICAL_ISR(&_mux);
#else
        interrupts();
#endif
    }

    bool popRx(RxItem &out) {
        bool ok = false;
#if defined(ESP32)
        portENTER_CRITICAL(&_mux);
#else
        noInterrupts();
#endif
        if (_rxTail != _rxHead) {
            out = _rxQ[_rxTail];
            _rxTail = (_rxTail + 1) % RX_Q_SIZE;
            ok = true;
        }
#if defined(ESP32)
        portEXIT_CRITICAL(&_mux);
#else
        interrupts();
#endif
        return ok;
    }

    void addPeerRaw(const uint8_t mac[6]) {
#if defined(ESP32)
        if (!esp_now_is_peer_exist(mac)) {
            esp_now_peer_info_t p = {};
            memcpy(p.peer_addr, mac, 6);
            p.channel = CGB_ESP_CHANNEL;
            p.ifidx   = WIFI_IF_STA;
            p.encrypt = false;
            esp_now_add_peer(&p);
        }
#elif defined(ESP8266)
        if (!esp_now_is_peer_exist(const_cast<uint8_t *>(mac))) {
            esp_now_add_peer(const_cast<uint8_t *>(mac), ESP_NOW_ROLE_COMBO, CGB_ESP_CHANNEL, nullptr, 0);
        }
#endif
    }

    bool sendRaw(const uint8_t mac[6], const void *buf, size_t len) {
        addPeerRaw(mac);
#if defined(ESP32)
        return (esp_now_send(mac, reinterpret_cast<const uint8_t *>(buf), len) == ESP_OK);
#elif defined(ESP8266)
        return (esp_now_send(const_cast<uint8_t *>(mac),
                             const_cast<uint8_t *>(reinterpret_cast<const uint8_t *>(buf)),
                             static_cast<int>(len)) == 0);
#endif
    }

    void sendHello(const uint8_t destMac[6]) {
        CgbEspDevHelloPkt h = {};
        cgbEspInitHeader(h.hdr, ESP_PKT_DEV_HELLO, ++_txSeq);
        h.flags       = _reqConnect ? DEV_FLAG_REQ_CONNECT : DEV_FLAG_NONE;
        h.caps        = DEV_CAP_WATCH_CMD;
        h.widgetCount = _widgetCount;
        cgbEspCopyStr(h.devName, sizeof(h.devName), _devName);
        cgbEspCopyStr(h.devDesc, sizeof(h.devDesc), _devDesc);
        sendRaw(destMac, &h, sizeof(h));
    }

    bool sendWatchCmd(CgbEspWatchCmd cmd, int16_t param, const char *text) {
        if (!_ready || !_connected) return false;
        CgbEspWatchCmdPkt p = {};
        cgbEspInitHeader(p.hdr, ESP_PKT_WATCH_CMD, ++_txSeq);
        p.cmd   = static_cast<uint8_t>(cmd);
        p.param = param;
        if (text) cgbEspCopyStr(p.text, sizeof(p.text), text);
        return sendRaw(_watchMac, &p, sizeof(p));
    }

    int8_t addWidgetRaw(uint8_t id, CgbEspWidgetType type, uint8_t flags,
                        int16_t minVal, int16_t maxVal, int16_t step, int16_t value,
                        const char *label, const char *text) {
        if (_widgetCount >= CGB_ESP_MAX_WIDGETS) return -1;
        CgbEspUiWidgetPkt &w = _widgets[_widgetCount];
        memset(&w, 0, sizeof(w));
        w.id     = id;
        w.type   = static_cast<uint8_t>(type);
        w.flags  = flags;
        w.minVal = minVal;
        w.maxVal = maxVal;
        w.step   = step;
        w.value  = value;
        cgbEspCopyStr(w.label, sizeof(w.label), label ? label : "");
        cgbEspCopyStr(w.text,  sizeof(w.text),  text  ? text  : "");
        return static_cast<int8_t>(_widgetCount++);
    }

    int findWidget(uint8_t id) const {
        for (uint8_t i = 0; i < _widgetCount; ++i) {
            if (_widgets[i].id == id) return i;
        }
        return -1;
    }

    void setConnectedState(bool conn) {
        if (_connected != conn) {
            _connected = conn;
            if (_onConnect) _onConnect(conn);
        }
    }

    void handlePacket(const uint8_t mac[6], const CgbEspPacket &pkt) {
        switch (pkt.hdr.type) {
            case ESP_PKT_WATCH_SCAN:
                sendHello(mac);
                break;

            case ESP_PKT_CONNECT:
                memcpy(_watchMac, mac, 6);
                addPeerRaw(_watchMac);
                _lastWatchRxMs = millis();
                _lastHbTxMs    = millis();
                _reqConnect    = false;
                setConnectedState(true);
                pushUi();
                break;

            case ESP_PKT_CTRL_EVENT:
                if (_connected && memcmp(mac, _watchMac, 6) == 0) {
                    _lastWatchRxMs = millis();
                    int idx = findWidget(pkt.ctrlEvent.widgetId);
                    if (idx >= 0) {
                        if (pkt.ctrlEvent.event == EV_CHANGE) {
                            _widgets[idx].value = pkt.ctrlEvent.value;
                        } else if (pkt.ctrlEvent.event == EV_TEXT) {
                            cgbEspCopyStr(_widgets[idx].text, sizeof(_widgets[idx].text), pkt.ctrlEvent.text);
                        }
                    }
                    if (_onEvent) {
                        _onEvent(pkt.ctrlEvent.widgetId, pkt.ctrlEvent.event,
                                 pkt.ctrlEvent.value, pkt.ctrlEvent.text);
                    }
                }
                break;

            case ESP_PKT_WATCH_INFO:
                if (_connected && memcmp(mac, _watchMac, 6) == 0) {
                    _lastWatchRxMs = millis();
                    if (_onWatchInfo) _onWatchInfo(pkt.watchInfo);
                }
                break;

            case ESP_PKT_HEARTBEAT:
                if (_connected && memcmp(mac, _watchMac, 6) == 0) {
                    _lastWatchRxMs = millis();
                }
                break;

            case ESP_PKT_BYE:
                if (_connected && memcmp(mac, _watchMac, 6) == 0) {
                    setConnectedState(false);
                }
                break;

            default:
                break;
        }
    }

    bool              _ready         = false;
    bool              _connected     = false;
    bool              _reqConnect    = false;
    char              _devName[24]   = {};
    char              _devDesc[24]   = {};
    uint8_t           _watchMac[6]   = {};
    uint16_t          _txSeq         = 0;
    uint32_t          _lastHelloMs   = 0;
    uint32_t          _lastHbTxMs    = 0;
    uint32_t          _lastWatchRxMs = 0;

    CgbEspUiWidgetPkt _widgets[CGB_ESP_MAX_WIDGETS] = {};
    uint8_t           _widgetCount = 0;

    EventCallback     _onEvent     = nullptr;
    WatchInfoCallback _onWatchInfo = nullptr;
    ConnectCallback   _onConnect   = nullptr;

    RxItem            _rxQ[RX_Q_SIZE] = {};
    volatile int      _rxHead = 0;
    volatile int      _rxTail = 0;
};
