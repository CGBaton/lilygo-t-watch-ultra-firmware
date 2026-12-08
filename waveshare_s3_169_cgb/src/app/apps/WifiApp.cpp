#include "WifiApp.h"

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <time.h>
#include <stdio.h>
#include <string.h>

namespace {

static constexpr const char *kPrefsNs = "cgb_wifi_cfg";

static const char *const kKbLow[4][8] = {
    {"q", "w", "e", "r", "t", "y", "u", "i"},
    {"o", "p", "a", "s", "d", "f", "g", "h"},
    {"j", "k", "l", "z", "x", "c", "v", "b"},
    {"n", "m", ".", "_", "-", "@", "!", "?"},
};
static const char *const kKbUp[4][8] = {
    {"Q", "W", "E", "R", "T", "Y", "U", "I"},
    {"O", "P", "A", "S", "D", "F", "G", "H"},
    {"J", "K", "L", "Z", "X", "C", "V", "B"},
    {"N", "M", ".", "_", "-", "@", "!", "?"},
};
static const char *const kKbNum[4][8] = {
    {"1", "2", "3", "4", "5", "6", "7", "8"},
    {"9", "0", "+", "-", "*", "/", "=", "%"},
    {"(", ")", ":", ";", "#", "$", "&", "^"},
    {".", ",", "!", "?", "'", "\"", "_", "~"},
};

} // namespace

WifiApp::WifiApp() {}

void WifiApp::loadSavedCreds() {
    Preferences prefs;
    if (prefs.begin(kPrefsNs, true)) {
        String s = prefs.getString("ssid", "");
        String p = prefs.getString("pass", "");
        strncpy(_savedSsid, s.c_str(), sizeof(_savedSsid) - 1);
        strncpy(_savedPass, p.c_str(), sizeof(_savedPass) - 1);
        prefs.end();
    }
}

void WifiApp::saveCreds(const char *ssid, const char *pass) {
    strncpy(_savedSsid, ssid ? ssid : "", sizeof(_savedSsid) - 1);
    strncpy(_savedPass, pass ? pass : "", sizeof(_savedPass) - 1);
    Preferences prefs;
    if (prefs.begin(kPrefsNs, false)) {
        prefs.putString("ssid", _savedSsid);
        prefs.putString("pass", _savedPass);
        prefs.end();
    }
}

void WifiApp::startAsyncScan() {
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_STA);
    WiFi.scanDelete();
    WiFi.scanNetworks(true, false, false, 160);
    _scanning = true;
    snprintf(_status, sizeof(_status), "SCANNING CH 1-13...");
}

void WifiApp::onEnter() {
    loadSavedCreds();
    _view       = View::LIST;
    _scroll     = 0;
    _connecting = false;
    _ntpDone    = false;
    startAsyncScan();
}

void WifiApp::onExit() {
    WiFi.scanDelete();
    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_OFF);
    _scanning   = false;
    _connecting = false;
    _view       = View::LIST;
}

void WifiApp::syncNtpToRtc(HardwareManager &hw, const ThemeManager &themes) {
    long tzSec = static_cast<long>(themes.utcOffsetHours()) * 3600L;
    configTime(tzSec, 0, "pool.ntp.org", "time.nist.gov", "time.google.com");

    struct tm ti;
    if (getLocalTime(&ti, 4500)) {
        WatchDateTime dt;
        dt.year   = static_cast<uint16_t>(ti.tm_year + 1900);
        dt.month  = static_cast<uint8_t>(ti.tm_mon + 1);
        dt.day    = static_cast<uint8_t>(ti.tm_mday);
        dt.hour   = static_cast<uint8_t>(ti.tm_hour);
        dt.minute = static_cast<uint8_t>(ti.tm_min);
        dt.second = static_cast<uint8_t>(ti.tm_sec);
        hw.setDateTime(dt);
        _ntpDone = true;
        snprintf(_status, sizeof(_status), "NTP OK %02u:%02u", dt.hour, dt.minute);
        Serial.printf("[WIFI] NTP synced RTC: %04u-%02u-%02u %02u:%02u:%02u (UTC%+d)\n",
                      dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second,
                      static_cast<int>(themes.utcOffsetHours()));
    } else {
        snprintf(_status, sizeof(_status), "CONNECTED (NO NTP)");
    }
}

void WifiApp::connectSelected(const char *ssid, const char *pass, HardwareManager &hw, const ThemeManager &themes) {
    (void)hw;
    (void)themes;
    WiFi.scanDelete();
    _scanning = false;
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, (pass && pass[0]) ? pass : nullptr);
    saveCreds(ssid, pass ? pass : "");
    _connecting     = true;
    _ntpDone        = false;
    _connectStartMs = millis();
    snprintf(_status, sizeof(_status), "CONNECTING...");
}

void WifiApp::update(HardwareManager &hw, const ThemeManager &themes) {
    if (_scanning) {
        int n = WiFi.scanComplete();
        if (n >= 0) {
            _scanning = false;
            _netCount = (n > MAX_NETS) ? MAX_NETS : n;
            for (int i = 0; i < _netCount; ++i) {
                String s = WiFi.SSID(i);
                strncpy(_nets[i].ssid, s.c_str(), sizeof(_nets[i].ssid) - 1);
                _nets[i].ssid[sizeof(_nets[i].ssid) - 1] = '\0';
                _nets[i].rssi    = WiFi.RSSI(i);
                _nets[i].secured = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
            }
            WiFi.scanDelete();
            snprintf(_status, sizeof(_status), "FOUND %d AP", _netCount);
        } else if (n == -2) {
            _scanning = false;
            snprintf(_status, sizeof(_status), "SCAN IDLE");
        }
    }

    if (_connecting) {
        if (WiFi.status() == WL_CONNECTED) {
            _connecting = false;
            snprintf(_status, sizeof(_status), "SYNCING NTP...");
            syncNtpToRtc(hw, themes);
        } else if (millis() - _connectStartMs > 12000) {
            _connecting = false;
            snprintf(_status, sizeof(_status), "CONNECT FAILED");
        }
    }
}

void WifiApp::appendChar(const char *s) {
    if (!s || !*s) return;
    int add = static_cast<int>(strlen(s));
    if (_passLen + add >= static_cast<int>(sizeof(_passBuf)) - 1) return;
    memcpy(_passBuf + _passLen, s, add);
    _passLen += add;
    _passBuf[_passLen] = '\0';
}

void WifiApp::backspace() {
    if (_passLen <= 0) return;
    _passBuf[--_passLen] = '\0';
}

bool WifiApp::handleTouch(const TouchEvent &ev, HardwareManager &hw, const ThemeManager &themes) {
    if (_view == View::PASSWORD) {
        if (ev.type == GestureType::SWIPE_RIGHT) { _view = View::LIST; return true; }
        if (ev.type != GestureType::TAP) return true;
        if (ev.y < 48) {
            if (ev.x < 50) { _view = View::LIST; return true; }
            if (ev.x >= 174) {
                connectSelected(_selSsid, _passBuf, hw, themes);
                _view = View::LIST;
                return true;
            }
            return true;
        }
        if (ev.y >= 54 && ev.y < 218) {
            int r = (ev.y - 54) / 41;
            int c = (ev.x - 4) / 29;
            if (r >= 0 && r < 4 && c >= 0 && c < 8) {
                const char *ch = (_kbPage == 0) ? kKbUp[r][c]
                               : (_kbPage == 1) ? kKbLow[r][c]
                                                : kKbNum[r][c];
                appendChar(ch);
            }
            return true;
        }
        if (ev.y >= 220) {
            if (ev.x < 78) _kbPage = (_kbPage + 1) % 3;
            else if (ev.x < 166) appendChar(" ");
            else backspace();
        }
        return true;
    }

    // LIST view
    if (ev.type == GestureType::SWIPE_RIGHT) return false;
    if (ev.type == GestureType::SWIPE_UP)   { if (_scroll + 1 < _netCount) _scroll++; return true; }
    if (ev.type == GestureType::SWIPE_DOWN) { if (_scroll > 0) _scroll--; return true; }
    if (ev.type != GestureType::TAP) return true;

    // Header: < back left, SCAN / NTP right
    if (ev.y < 44) {
        if (ev.x < 68) return false;
        if (ev.x >= 162) {
            if (WiFi.status() == WL_CONNECTED) syncNtpToRtc(hw, themes);
            else startAsyncScan();
        }
        return true;
    }

    // Saved quick-connect banner (y=48..76) if we have saved SSID
    int listTop = 76;
    if (ev.y >= 46 && ev.y < 76) {
        if (_savedSsid[0] && WiFi.status() != WL_CONNECTED) {
            connectSelected(_savedSsid, _savedPass, hw, themes);
        } else if (WiFi.status() == WL_CONNECTED) {
            syncNtpToRtc(hw, themes);
        } else {
            startAsyncScan();
        }
        return true;
    }

    if (ev.y >= listTop) {
        int idx = (ev.y - listTop) / 42 + _scroll;
        if (idx >= 0 && idx < _netCount) {
            strncpy(_selSsid, _nets[idx].ssid, sizeof(_selSsid) - 1);
            if (!_nets[idx].secured) {
                connectSelected(_selSsid, "", hw, themes);
            } else {
                if (strcmp(_selSsid, _savedSsid) == 0) {
                    strncpy(_passBuf, _savedPass, sizeof(_passBuf) - 1);
                } else {
                    _passBuf[0] = '\0';
                }
                _passLen = static_cast<int>(strlen(_passBuf));
                _kbPage  = 1;
                _view    = View::PASSWORD;
            }
        }
    }
    return true;
}

void WifiApp::render(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    if (_view == View::PASSWORD) {
        canvas.drawChevron(26, 28, 6, 6, -2, 2, colHi);
        canvas.fillChamferRect(44, 14, 128, 30, 5, colBg);
        canvas.drawChamferRect(44, 14, 128, 30, 5, 1, colMid);

        const char *vis = _passBuf;
        while (canvas.measureText(vis, 1, 1) > 114 && *vis) vis++;
        char dispTxt[72];
        snprintf(dispTxt, sizeof(dispTxt), "%s_", vis);
        canvas.drawText(50, 25, dispTxt, 1, colHi, 1);

        canvas.fillChamferRect(176, 14, 48, 30, 5, colHi);
        canvas.drawTextCentered(200, 25, "JOIN", 1, 0x0000, 1);

        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 8; ++c) {
                int kx = 4 + c * 29;
                int ky = 54 + r * 41;
                canvas.fillChamferRect(kx, ky, 27, 37, 4, colBg);
                canvas.drawChamferRect(kx, ky, 27, 37, 4, 1, colDim);
                const char *lbl = (_kbPage == 0) ? kKbUp[r][c]
                                : (_kbPage == 1) ? kKbLow[r][c]
                                                 : kKbNum[r][c];
                canvas.drawTextCentered(kx + 13, ky + 11, lbl, 2, colHi, 1);
            }
        }

        static const char *kPages[3] = {"ABC", "abc", "123"};
        canvas.fillChamferRect(12, 222, 66, 38, 6, colBg);
        canvas.drawChamferRect(12, 222, 66, 38, 6, 1, colMid);
        canvas.drawTextCentered(45, 234, kPages[_kbPage], 2, colHi, 1);

        canvas.fillChamferRect(84, 222, 80, 38, 6, colBg);
        canvas.drawChamferRect(84, 222, 80, 38, 6, 1, colMid);
        canvas.drawTextCentered(124, 237, "SPACE", 1, colHi, 1);

        canvas.fillChamferRect(170, 222, 58, 38, 6, colBg);
        canvas.drawChamferRect(170, 222, 58, 38, 6, 1, colHi);
        canvas.drawTextCentered(199, 237, "DEL", 1, colHi, 1);
        return;
    }

    // Header
    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawTextCentered(106, 17, "WI-FI", 2, colHi, 1);

    canvas.fillChamferRect(160, 14, 58, 22, 5, colBg);
    canvas.drawChamferRect(160, 14, 58, 22, 5, 1, colMid);
    canvas.drawTextCentered(189, 21, (WiFi.status() == WL_CONNECTED) ? "NTP" : "SCAN", 1, colHi, 1);

    // Status strip
    canvas.fillChamferRect(12, 46, 216, 24, 4, colBg);
    canvas.drawChamferRect(12, 46, 216, 24, 4, 1, colDim);
    canvas.drawTextCentered(120, 54, _status, 1, colMid, 1);

    if (_netCount == 0) {
        canvas.drawTextCentered(120, 142, _scanning ? "SCANNING..." : "NO AP FOUND", 2, colDim, 1);
        return;
    }

    int y = 76;
    for (int i = _scroll; i < _netCount && y + 36 <= 264; ++i) {
        const NetItem &n = _nets[i];
        canvas.fillChamferRect(12, y, 216, 36, 5, colBg);
        canvas.drawChamferRect(12, y, 216, 36, 5, 1, colDim);

        char nameBuf[18];
        snprintf(nameBuf, sizeof(nameBuf), "%.16s", n.ssid[0] ? n.ssid : "<HIDDEN>");
        canvas.drawText(20, y + 7, nameBuf, 1, colHi, 1);

        char info[24];
        snprintf(info, sizeof(info), "%ld dBm %s",
                 static_cast<long>(n.rssi), n.secured ? "LOCK" : "OPEN");
        canvas.drawText(20, y + 21, info, 1, colDim, 1);
        canvas.drawChevron(214, y + 18, 4, 4, 2, 1, colMid);
        y += 42;
    }
}

void WifiApp::runSerialScan() {
    Serial.println("WIFISCAN BEGIN");
    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_STA);
    WiFi.scanDelete();
    int n = WiFi.scanNetworks(false, false, false, 180);
    Serial.printf("WIFISCAN FOUND count=%d\n", n);
    int limit = (n > 10) ? 10 : n;
    for (int i = 0; i < limit; ++i) {
        Serial.printf("  [%d] SSID=\"%s\" RSSI=%d CH=%d ENC=%d\n",
                      i, WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.channel(i),
                      static_cast<int>(WiFi.encryptionType(i)));
    }
    WiFi.scanDelete();
    WiFi.mode(WIFI_OFF);
    Serial.println("WIFISCAN DONE");
}
