#include "RadioApps.h"
#include "../../hw/BoardConfig.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <Preferences.h>
#include <SPI.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

namespace {

static bool rectHit(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static volatile bool s_loraDio1Flag = false;
static void IRAM_ATTR loraDio1Isr() {
    s_loraDio1Flag = true;
}

// Configure ESP32-S3 Wi-Fi regulatory domain to allow all 2.4 GHz channels 1..13
static void configureWifiCountry13() {
    wifi_country_t cc = {};
    cc.cc[0] = '0';
    cc.cc[1] = '1';
    cc.cc[2] = ' ';
    cc.schan = 1;
    cc.nchan = 13;
    cc.max_tx_power = 20;
    cc.policy = WIFI_COUNTRY_POLICY_MANUAL;
    esp_wifi_set_country(&cc);
}

// Howard Hinnant civil date -> days since 1970-01-01
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= (m <= 2) ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097LL + static_cast<int64_t>(doe) - 719468LL;
}

static double parseNmeaCoord(const char *val, char hemi) {
    if (!val || !*val) return 0.0;
    double raw = atof(val);
    int deg = static_cast<int>(raw / 100.0);
    double mins = raw - deg * 100.0;
    double dec = static_cast<double>(deg) + mins / 60.0;
    if (hemi == 'S' || hemi == 'W') dec = -dec;
    return dec;
}

static void drawRssiBars(Canvas &c, int x, int y, int32_t rssi, uint16_t fg, uint16_t dim) {
    int bars = 1;
    if (rssi >= -55) bars = 4;
    else if (rssi >= -68) bars = 3;
    else if (rssi >= -80) bars = 2;
    for (int i = 0; i < 4; ++i) {
        int bh = 5 + i * 4;
        c.fillRect(x + i * 6, y + (17 - bh), 4, bh, (i < bars) ? fg : dim);
    }
}

// Shared compact keyboard rows (used by Wi-Fi password & LoRa message composer)
static const char *kKbRows[3][3] = {
    {"qwertyuiop", "asdfghjkl",  "zxcvbnm._-"},
    {"QWERTYUIOP", "ASDFGHJKL",  "ZXCVBNM!?/"},
    {"1234567890", "@#$%&*+-=",  ":;()[]<>.,"}
};

} // namespace

// ============================================================================
// 1. WifiApp (Bulletproof ESP32-S3 Async Scan, Connect, Keyboard & NTP Sync)
// ============================================================================
WifiApp::WifiApp() {
    loadSavedCreds();
}

void WifiApp::loadSavedCreds() {
    Preferences prefs;
    if (prefs.begin("cgb_wifi", true)) {
        String s = prefs.getString("ssid", "");
        String p = prefs.getString("pass", "");
        strncpy(_savedSsid, s.c_str(), sizeof(_savedSsid) - 1);
        strncpy(_savedPass, p.c_str(), sizeof(_savedPass) - 1);
        prefs.end();
    }
}

void WifiApp::saveCreds(const char *ssid, const char *pass) {
    strncpy(_savedSsid, ssid, sizeof(_savedSsid) - 1);
    _savedSsid[sizeof(_savedSsid) - 1] = '\0';
    strncpy(_savedPass, pass, sizeof(_savedPass) - 1);
    _savedPass[sizeof(_savedPass) - 1] = '\0';
    Preferences prefs;
    if (prefs.begin("cgb_wifi", false)) {
        prefs.putString("ssid", _savedSsid);
        prefs.putString("pass", _savedPass);
        prefs.end();
    }
}

void WifiApp::onEnter() {
    _kbOpen = false;
}

void WifiApp::onExit() {
    // Leaving WI-FI app must not leave STA/SoftAP up with WIFI_PS_NONE —
    // that alone can empty the battery in a day while the screen is off.
    if (_enabled) {
        Serial.println("[WIFI] onExit → WIFI_OFF");
        setEnabled(false);
    }
}

void WifiApp::suspendForSleep() {
    if (_enabled) {
        Serial.println("[WIFI] display sleep → WIFI_OFF");
        setEnabled(false);
    }
}

bool WifiApp::isCgbDeviceSsid(const char *ssid) {
    if (!ssid || !*ssid) return false;
    return (strncmp(ssid, "CGB-", 4) == 0) || (strncmp(ssid, "CGB_", 4) == 0);
}

bool WifiApp::isSoftApLikeLink() const {
    if (WiFi.status() != WL_CONNECTED) return false;
    if (_joinIsCgbDevice || isCgbDeviceSsid(WiFi.SSID().c_str())) return true;
    IPAddress lip = WiFi.localIP();
    IPAddress gw  = WiFi.gatewayIP();
    if (lip[0] == 192 && lip[1] == 168 && lip[2] == 4) return true;
    if (gw[0] == 192 && gw[1] == 168 && gw[2] == 4 && gw[3] == 1) return true;
    return false;
}

void WifiApp::scheduleHtmlProbe(uint32_t delayMs) {
    _htmlProbePending = true;
    _htmlProbeFailed  = false;
    _htmlProbeAtMs = millis() + delayMs; // SoftAP DHCP / HTTP need settle time
}

void WifiApp::tryHtmlProbe() {
    _htmlProbePending = false;
    if (WiFi.status() != WL_CONNECTED) {
        _htmlProbeFailed = true;
        snprintf(_statusMsg, sizeof(_statusMsg), "NO WIFI");
        return;
    }

    IPAddress gw = WiFi.gatewayIP();
    IPAddress lip = WiFi.localIP();
    const bool softApLike = isSoftApLikeLink();

    // Always try classic SoftAP AP IP, then DHCP gateway (if different)
    char hosts[3][24];
    int hostCount = 0;
    auto addHost = [&](const char *h) {
        if (!h || !*h || hostCount >= 3) return;
        for (int i = 0; i < hostCount; ++i) {
            if (strcmp(hosts[i], h) == 0) return;
        }
        strncpy(hosts[hostCount], h, sizeof(hosts[0]) - 1);
        hosts[hostCount][sizeof(hosts[0]) - 1] = '\0';
        ++hostCount;
    };
    addHost("192.168.4.1");
    if (gw != IPAddress((uint32_t)0)) {
        char gwBuf[24];
        snprintf(gwBuf, sizeof(gwBuf), "%u.%u.%u.%u", gw[0], gw[1], gw[2], gw[3]);
        addHost(gwBuf);
    }
    // Some SoftAPs put STA on 192.168.4.x with AP at .1 already covered;
    // also try .1 of the STA subnet when not classic SoftAP.
    if (!(lip[0] == 192 && lip[1] == 168 && lip[2] == 4)) {
        char alt[24];
        snprintf(alt, sizeof(alt), "%u.%u.%u.1", lip[0], lip[1], lip[2]);
        addHost(alt);
    }

    snprintf(_statusMsg, sizeof(_statusMsg), "PROBE HTML...");
    Serial.printf("[WIFI] HTML probe ssid=%s softApLike=%d lip=%u.%u.%u.%u gw=%u.%u.%u.%u\n",
                  WiFi.SSID().c_str(), softApLike ? 1 : 0,
                  lip[0], lip[1], lip[2], lip[3],
                  gw[0], gw[1], gw[2], gw[3]);

    bool ok = false;
    for (int i = 0; i < hostCount && !ok; ++i) {
        Serial.printf("[WIFI] try host %s (loose=%d)\n", hosts[i], softApLike ? 1 : 0);
        ok = _html.fetchFromSoftAp(hosts[i], softApLike /* loose on SoftAP/CGB */);
        if (!ok && softApLike) {
            // SoftAP: one more attempt with loose forced even if fingerprint was strict
            ok = _html.fetchFromSoftAp(hosts[i], true);
        }
    }

    if (ok) {
        _htmlProbeFailed = false;
        _htmlProbeTries  = 0;
        snprintf(_statusMsg, sizeof(_statusMsg), "HTML %d WIDGETS", _html.widgetCount());
        Serial.printf("[WIFI] HTML CTRL OK widgets=%d title=%s host=%s\n",
                      _html.widgetCount(), _html.pageTitle(), _html.host());
        return;
    }

    // Retry a couple times on SoftAP — HTTP server may not be ready yet
    if (softApLike && _htmlProbeTries < 2) {
        ++_htmlProbeTries;
        Serial.printf("[WIFI] SoftAP HTML retry %u (%s)\n",
                      _htmlProbeTries, _html.lastError());
        snprintf(_statusMsg, sizeof(_statusMsg), "RETRY %s",
                 _html.lastError()[0] ? _html.lastError() : "HTML");
        scheduleHtmlProbe(700);
        return;
    }

    _htmlProbeFailed = true;
    if (softApLike) {
        if (_html.lastError()[0]) {
            snprintf(_statusMsg, sizeof(_statusMsg), "%s", _html.lastError());
        } else {
            snprintf(_statusMsg, sizeof(_statusMsg), "NO PAGE");
        }
        Serial.printf("[WIFI] SoftAP HTML FAIL: %s (http=%d) — flash example_html_device?\n",
                      _statusMsg, _html.lastHttpCode());
    } else {
        // Normal home router: stay on IP / NTP UI, do not scare with SoftAP errors
        IPAddress ip = WiFi.localIP();
        snprintf(_statusMsg, sizeof(_statusMsg), "IP %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        Serial.println("[WIFI] No CGB HTML control page (normal router)");
    }
}

void WifiApp::hardenStaRadio() {
    WiFi.persistent(false);
    WiFi.setSleep(false);
    esp_wifi_set_ps(WIFI_PS_NONE);
    // Max legal TX helps short-range SoftAP association vs phones
    WiFi.setTxPower(WIFI_POWER_19_5dBm);
    configureWifiCountry13();
}

void WifiApp::setEnabled(bool on) {
    if (on && !_staAllowed) {
        snprintf(_statusMsg, sizeof(_statusMsg), "WI-FI OFF IN PROCESSES");
        Serial.println("[WIFI] start skipped — WI-FI OFF in PROCESSES");
        return;
    }
    if (on == _enabled) return;
    _enabled = on;
    if (on) {
        // Clean leave any AP/ESP-NOW mode left by NOTES/CHAT/ESP apps
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
        hardenStaRadio();
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(false, true); // drop stale STA IP without wiping NVS (persistent=false)

        _scanning = false;
        _connecting = false;
        _connectArmed = false;
        _ntpSyncing = false;
        _netCount = 0;
        _html.close();
        _htmlProbePending = false;
        _htmlProbeFailed  = false;
        _htmlProbeTries   = 0;
        snprintf(_statusMsg, sizeof(_statusMsg), "STARTING WI-FI...");
        // Defer scan 180 ms non-blockingly so ESP32-S3 STA radio fully starts before scan
        _pendingScanAtMs = millis() + 180;
    } else {
        _html.close();
        _htmlProbePending = false;
        _htmlProbeFailed  = false;
        _htmlProbeTries   = 0;
        _connectArmed = false;
        WiFi.scanDelete();
        WiFi.disconnect(false, false);
        WiFi.mode(WIFI_OFF);
        _scanning = false;
        _connecting = false;
        _ntpSyncing = false;
        _pendingScanAtMs = 0;
        _netCount = 0;
        snprintf(_statusMsg, sizeof(_statusMsg), "WI-FI OFF");
    }
}

void WifiApp::ensureOnAndScan() {
    _kbOpen = false;
    _html.close();
    _htmlProbePending = false;
    if (!_enabled) {
        setEnabled(true); // arms deferred scan
        snprintf(_statusMsg, sizeof(_statusMsg), "WIFI ON — SCAN...");
        return;
    }
    // Already on: refresh radio + scan now (async)
    hardenStaRadio();
    startScan();
}

void WifiApp::startScan() {
    if (!_enabled) return;
    _pendingScanAtMs = 0;
    _connectArmed = false;
    // Mid-connect aborts scan — cancel arm/connect first
    if (_connecting || WiFi.status() == WL_CONNECTED) {
        // Keep association if already joined; still allow scan on ESP32
    } else {
        WiFi.disconnect(false, false);
        _connecting = false;
    }
    hardenStaRadio();
    WiFi.mode(WIFI_STA);
    WiFi.scanDelete();
    // Active scan CH1–13, show_hidden, longer dwell so phone hotspots appear
    // (ESP32-S3 is 2.4 GHz only — 5 GHz-only phone hotspot will never list)
    int r = WiFi.scanNetworks(true /*async*/, true /*show_hidden*/, false /*passive*/, 550);
    if (r == WIFI_SCAN_RUNNING) {
        _scanning = true;
        snprintf(_statusMsg, sizeof(_statusMsg), "SCAN 2.4GHz CH1-13");
    } else if (r >= 0) {
        _scanning = false;
        _netCount = (r > MAX_NETS) ? MAX_NETS : r;
        for (int i = 0; i < _netCount; ++i) {
            String s = WiFi.SSID(i);
            strncpy(_nets[i].ssid, s.c_str(), sizeof(_nets[i].ssid) - 1);
            _nets[i].ssid[sizeof(_nets[i].ssid) - 1] = '\0';
            _nets[i].rssi      = WiFi.RSSI(i);
            _nets[i].channel   = WiFi.channel(i);
            _nets[i].encrypted = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
            uint8_t *b = WiFi.BSSID(i);
            if (b) {
                memcpy(_nets[i].bssid, b, 6);
                _nets[i].hasBssid = true;
            } else {
                memset(_nets[i].bssid, 0, 6);
                _nets[i].hasBssid = false;
            }
        }
        WiFi.scanDelete();
        _page = 0;
        if (_netCount == 0) {
            snprintf(_statusMsg, sizeof(_statusMsg), "NONE — HOTSPOT 2.4GHz?");
        } else {
            snprintf(_statusMsg, sizeof(_statusMsg), "FOUND %d NETS", _netCount);
        }
    } else {
        _scanning = false;
        snprintf(_statusMsg, sizeof(_statusMsg), "SCAN ERR %d", r);
    }
}

void WifiApp::beginArmedConnect() {
    _connectArmed = false;
    if (!_enabled || !_joinSsid[0]) return;

    hardenStaRadio();
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(!_joinIsCgbDevice); // SoftAP: avoid reconnect storms that drop STA

    const char *pass = _joinPass[0] ? _joinPass : nullptr;
    const uint8_t *bssid = _joinHasBssid ? _joinBssid : nullptr;
    int32_t ch = (_joinChannel >= 1 && _joinChannel <= 13) ? _joinChannel : 0;

    // Channel + BSSID make ESP32↔ESP SoftAP association reliable (phones tolerate omniscient scan)
    if (pass) {
        WiFi.begin(_joinSsid, pass, ch, bssid, true);
    } else {
        // Open SoftAP: never pass "" (some stacks treat empty as WPA secret)
        WiFi.begin(_joinSsid, (const char *)nullptr, ch, bssid, true);
    }

    _connecting = true;
    _connectStartMs = millis();
    Serial.printf("[WIFI] begin ssid='%s' pass=%s ch=%ld bssid=%s\n",
                  _joinSsid,
                  pass ? "yes" : "open",
                  static_cast<long>(ch),
                  bssid ? "yes" : "no");
    snprintf(_statusMsg, sizeof(_statusMsg), "JOIN %.14s", _joinSsid);
}

void WifiApp::startConnect(const char *ssid, const char *pass, int32_t channel, const uint8_t *bssid) {
    if (!_enabled || !ssid || !*ssid) return;
    _pendingScanAtMs = 0;
    _html.close();
    _htmlProbePending = false;
    _htmlProbeFailed  = false;
    _htmlProbeTries   = 0;
    if (_scanning) {
        WiFi.scanDelete();
        _scanning = false;
    }
    _joinIsCgbDevice = isCgbDeviceSsid(ssid);
    saveCreds(ssid, pass ? pass : "");

    strncpy(_joinSsid, ssid, sizeof(_joinSsid) - 1);
    _joinSsid[sizeof(_joinSsid) - 1] = '\0';
    if (pass && *pass) {
        strncpy(_joinPass, pass, sizeof(_joinPass) - 1);
        _joinPass[sizeof(_joinPass) - 1] = '\0';
    } else {
        _joinPass[0] = '\0';
    }
    _joinChannel = channel;
    if (bssid) {
        memcpy(_joinBssid, bssid, 6);
        _joinHasBssid = true;
    } else {
        memset(_joinBssid, 0, 6);
        _joinHasBssid = false;
        // Recover channel/BSSID from last scan if caller omitted them
        for (int i = 0; i < _netCount; ++i) {
            if (strcmp(_nets[i].ssid, ssid) == 0) {
                if (_joinChannel <= 0) _joinChannel = _nets[i].channel;
                if (_nets[i].hasBssid) {
                    memcpy(_joinBssid, _nets[i].bssid, 6);
                    _joinHasBssid = true;
                }
                break;
            }
        }
    }

    // SoftAP association fails often if begin() races disconnect — settle first
    hardenStaRadio();
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, true);
    _connecting = false;
    _connectArmed = true;
    _connectArmedAtMs = millis() + (_joinIsCgbDevice ? 220 : 120);
    snprintf(_statusMsg, sizeof(_statusMsg), "JOIN %.14s", ssid);
    Serial.printf("[WIFI] arm join ssid='%s' ch=%ld cgb=%d settle=%u\n",
                  _joinSsid, static_cast<long>(_joinChannel),
                  _joinIsCgbDevice ? 1 : 0, _joinIsCgbDevice ? 220u : 120u);
}

void WifiApp::startNtpSync() {
    if (!_enabled || WiFi.status() != WL_CONNECTED) {
        snprintf(_statusMsg, sizeof(_statusMsg), "CONNECT WI-FI FIRST");
        return;
    }
    configTime(0, 0, "pool.ntp.org", "time.nist.gov", "time.google.com");
    _ntpSyncing = true;
    _ntpStartMs = millis();
    snprintf(_statusMsg, sizeof(_statusMsg), "SYNCING NTP...");
}

bool WifiApp::update(HardwareManager &hw, ThemeManager &themes) {
    if (!_enabled) return false;
    const uint32_t now = millis();

    // Deferred post-enable scan (allows ESP32-S3 Wi-Fi STA to start cleanly)
    if (_pendingScanAtMs != 0 && static_cast<int32_t>(now - _pendingScanAtMs) >= 0) {
        _pendingScanAtMs = 0;
        startScan();
        return true;
    }

    // Deferred SoftAP/router begin after disconnect settle
    if (_connectArmed && static_cast<int32_t>(now - _connectArmedAtMs) >= 0) {
        beginArmedConnect();
        return true;
    }

    if (now - _lastPollMs < 200) return false;
    _lastPollMs = now;

    bool dirty = false;

    // Keep SoftAP links awake — modem sleep can make AP drop / miss the STA
    if (WiFi.status() == WL_CONNECTED && (_joinIsCgbDevice || isSoftApLikeLink() || _html.active())) {
        WiFi.setSleep(false);
        esp_wifi_set_ps(WIFI_PS_NONE);
    }

    // Async Wi-Fi scan completion check
    if (_scanning) {
        int n = WiFi.scanComplete();
        if (n >= 0) {
            _scanning = false;
            _netCount = (n > MAX_NETS) ? MAX_NETS : n;
            for (int i = 0; i < _netCount; ++i) {
                String s = WiFi.SSID(i);
                strncpy(_nets[i].ssid, s.c_str(), sizeof(_nets[i].ssid) - 1);
                _nets[i].ssid[sizeof(_nets[i].ssid) - 1] = '\0';
                _nets[i].rssi      = WiFi.RSSI(i);
                _nets[i].channel   = WiFi.channel(i);
                _nets[i].encrypted = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
                uint8_t *b = WiFi.BSSID(i);
                if (b) {
                    memcpy(_nets[i].bssid, b, 6);
                    _nets[i].hasBssid = true;
                } else {
                    memset(_nets[i].bssid, 0, 6);
                    _nets[i].hasBssid = false;
                }
            }
            WiFi.scanDelete();
            _page = 0;
            if (_netCount == 0) {
                snprintf(_statusMsg, sizeof(_statusMsg), "NONE — HOTSPOT 2.4GHz?");
            } else {
                snprintf(_statusMsg, sizeof(_statusMsg), "FOUND %d NETS", _netCount);
            }
            Serial.printf("[WIFI] Async scan complete: %d networks (2.4GHz only)\n", n);
            dirty = true;
        } else if (n == WIFI_SCAN_FAILED) {
            _scanning = false;
            snprintf(_statusMsg, sizeof(_statusMsg), "SCAN FAILED");
            dirty = true;
        }
    }

    // Non-blocking connection state check
    if (_connecting) {
        wl_status_t st = WiFi.status();
        if (st == WL_CONNECTED) {
            _connecting = false;
            _cgbPassAttempt = 0;
            hardenStaRadio(); // stay associated — SoftAP LED/STA detect needs a live client
            IPAddress ip = WiFi.localIP();
            IPAddress gw = WiFi.gatewayIP();
            Serial.printf("[WIFI] ASSOCIATED ssid='%s' ch=%d rssi=%d ip=%u.%u.%u.%u gw=%u.%u.%u.%u\n",
                          WiFi.SSID().c_str(), WiFi.channel(), WiFi.RSSI(),
                          ip[0], ip[1], ip[2], ip[3],
                          gw[0], gw[1], gw[2], gw[3]);
            snprintf(_statusMsg, sizeof(_statusMsg), "IP %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
            _htmlProbeTries = 0;
            // SoftAP DHCP/HTTP need settle; keep STA up during probe (no disconnect)
            scheduleHtmlProbe(isSoftApLikeLink() || _joinIsCgbDevice ? 1100 : 500);
            dirty = true;
        } else if (st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL || (now - _connectStartMs > 14000)) {
            // CGB SoftAP common-password fallback: empty → 12345678 → keyboard
            if (_joinIsCgbDevice && _cgbPassAttempt == 0 &&
                (_joinPass[0] == '\0') &&
                (strcmp(_savedPass, "12345678") != 0)) {
                _cgbPassAttempt = 1;
                Serial.println("[WIFI] CGB SoftAP: retry with default pass 12345678");
                startConnect(_joinSsid[0] ? _joinSsid : _targetSsid, "12345678",
                             _joinChannel, _joinHasBssid ? _joinBssid : nullptr);
                dirty = true;
            } else {
                _connecting = false;
                WiFi.setAutoReconnect(false);
                snprintf(_statusMsg, sizeof(_statusMsg), "CONNECT FAILED");
                Serial.printf("[WIFI] CONNECT FAILED status=%d ssid='%s'\n",
                              static_cast<int>(st), _joinSsid);
                if (_joinIsCgbDevice) {
                    // Open on-watch keyboard for custom SoftAP password
                    _kbPage = 0;
                    _kbOpen = true;
                    _passBuf[0] = '\0';
                }
                dirty = true;
            }
        }
    }

    // Deferred SoftAP HTML control probe after join
    if (_htmlProbePending && static_cast<int32_t>(now - _htmlProbeAtMs) >= 0) {
        tryHtmlProbe();
        dirty = true;
    }
    if (_html.active() && _html.update()) {
        dirty = true;
    }

    // Non-blocking NTP completion check
    if (_ntpSyncing) {
        time_t utcNow = time(nullptr);
        if (utcNow > 1700000000L) {
            _ntpSyncing = false;
            hw.applyUtcEpochToRtc(static_cast<int64_t>(utcNow), themes.utcOffsetHours());
            WatchTime wt = hw.getTime();
            snprintf(_statusMsg, sizeof(_statusMsg), "NTP OK %02u:%02u:%02u", wt.hour, wt.minute, wt.second);
            dirty = true;
        } else if (now - _ntpStartMs > 8000) {
            _ntpSyncing = false;
            snprintf(_statusMsg, sizeof(_statusMsg), "NTP TIMEOUT");
            dirty = true;
        }
    }

    return dirty;
}

bool WifiApp::handleTouch(const TouchEvent &ev, HardwareManager &hw, ThemeManager &themes) {
    if (_html.active()) {
        // HTML CTRL consumes gestures; leave only via ESC (no swipe-right exit — conflicts with sliders)
        if (_html.handleTouch(ev)) {
            snprintf(_statusMsg, sizeof(_statusMsg), "HTML CLOSED");
        }
        return false;
    }

    if (_kbOpen) {
        if (ev.type == GestureType::SWIPE_RIGHT) {
            _kbOpen = false;
            return false;
        }
        if (ev.type == GestureType::TAP) {
            handleKeyboardTouch(ev.x, ev.y, hw);
        }
        return false;
    }

    if (ev.type == GestureType::SWIPE_RIGHT) {
        return true;
    }
    if (ev.type != GestureType::TAP) return false;

    const int x = ev.x, y = ev.y;

    // Header ESC button
    if (rectHit(x, y, 12, 16, 100, 56)) {
        return true;
    }

    // Top control row (y=88..134): ON/OFF | SCAN | NTP SYNC
    if (rectHit(x, y, 20, 88, 114, 44)) {
        setEnabled(!_enabled);
        return false;
    }
    if (rectHit(x, y, 144, 88, 110, 44)) {
        if (!_enabled) setEnabled(true);
        else startScan();
        return false;
    }
    if (rectHit(x, y, 264, 88, 126, 44)) {
        // On SoftAP / CGB links NTP is useless — use button as HTML probe/retry
        if (isSoftApLikeLink() || _htmlProbeFailed || _joinIsCgbDevice) {
            _htmlProbeTries = 0;
            snprintf(_statusMsg, sizeof(_statusMsg), "PROBE HTML...");
            scheduleHtmlProbe(120);
        } else {
            startNtpSync();
        }
        return false;
    }

    // Bottom timezone row (y=446..488): TZ -1 | TZ +1 | PAGE
    if (rectHit(x, y, 20, 446, 76, 42)) {
        themes.setUtcOffsetHours(themes.utcOffsetHours() - 1);
        return false;
    }
    if (rectHit(x, y, 224, 446, 76, 42)) {
        themes.setUtcOffsetHours(themes.utcOffsetHours() + 1);
        return false;
    }
    if (rectHit(x, y, 310, 446, 80, 42)) {
        if (_netCount > 4) {
            int pages = (_netCount + 3) / 4;
            _page = (_page + 1) % pages;
        }
        return false;
    }

    // Tap network rows (4 visible per page, y=194 + i*60, h=54)
    if (_enabled && _netCount > 0) {
        for (int row = 0; row < 4; ++row) {
            int idx = _page * 4 + row;
            if (idx >= _netCount) break;
            int ry = 194 + row * 60;
            if (rectHit(x, y, 20, ry, 370, 54)) {
                strncpy(_targetSsid, _nets[idx].ssid, sizeof(_targetSsid) - 1);
                _targetSsid[sizeof(_targetSsid) - 1] = '\0';
                _cgbPassAttempt = 0;
                const uint8_t *bssid = _nets[idx].hasBssid ? _nets[idx].bssid : nullptr;
                const int32_t ch = _nets[idx].channel;
                if (!_nets[idx].encrypted) {
                    startConnect(_targetSsid, "", ch, bssid);
                } else if (isCgbDeviceSsid(_targetSsid) && strcmp(_targetSsid, _savedSsid) != 0) {
                    // Prefer common SoftAP default before opening keyboard
                    strncpy(_passBuf, "12345678", sizeof(_passBuf) - 1);
                    _passBuf[sizeof(_passBuf) - 1] = '\0';
                    startConnect(_targetSsid, _passBuf, ch, bssid);
                } else {
                    if (strcmp(_targetSsid, _savedSsid) == 0) {
                        strncpy(_passBuf, _savedPass, sizeof(_passBuf) - 1);
                        _passBuf[sizeof(_passBuf) - 1] = '\0';
                    } else {
                        _passBuf[0] = '\0';
                    }
                    // Remember scan channel/BSSID for keyboard JOIN
                    _joinChannel = ch;
                    if (bssid) {
                        memcpy(_joinBssid, bssid, 6);
                        _joinHasBssid = true;
                    } else {
                        _joinHasBssid = false;
                    }
                    _kbPage = 0;
                    _kbOpen = true;
                }
                return false;
            }
        }
    }
    return false;
}

bool WifiApp::handleKeyboardTouch(int x, int y, HardwareManager &hw) {
    (void)hw;
    // Top bar: CANCEL (x=16..106, y=20..62) | JOIN (x=296..394, y=20..62)
    if (rectHit(x, y, 16, 20, 92, 44)) {
        _kbOpen = false;
        return true;
    }
    if (rectHit(x, y, 296, 20, 98, 44)) {
        _kbOpen = false;
        startConnect(_targetSsid, _passBuf, _joinChannel,
                     _joinHasBssid ? _joinBssid : nullptr);
        return true;
    }

    // Rows 0..2 at y = 178, 240, 302 (h=54)
    for (int r = 0; r < 3; ++r) {
        const char *rowStr = kKbRows[_kbPage][r];
        int len = static_cast<int>(strlen(rowStr));
        int ry = 178 + r * 62;
        int kw = (len == 10) ? 36 : 40;
        int gap = 3;
        int totalW = len * kw + (len - 1) * gap;
        int startX = (410 - totalW) / 2;
        if (y >= ry && y < ry + 54) {
            for (int c = 0; c < len; ++c) {
                int kx = startX + c * (kw + gap);
                if (x >= kx && x < kx + kw) {
                    size_t bl = strlen(_passBuf);
                    if (bl + 1 < sizeof(_passBuf)) {
                        _passBuf[bl] = rowStr[c];
                        _passBuf[bl + 1] = '\0';
                    }
                    return true;
                }
            }
        }
    }

    // Bottom control row y=366..424: MODE | SPACE | DEL | CLR
    if (rectHit(x, y, 14, 366, 92, 56)) {
        _kbPage = (_kbPage + 1) % 3;
        return true;
    }
    if (rectHit(x, y, 112, 366, 116, 56)) {
        size_t bl = strlen(_passBuf);
        if (bl + 1 < sizeof(_passBuf)) {
            _passBuf[bl] = ' ';
            _passBuf[bl + 1] = '\0';
        }
        return true;
    }
    if (rectHit(x, y, 234, 366, 82, 56)) {
        size_t bl = strlen(_passBuf);
        if (bl > 0) _passBuf[bl - 1] = '\0';
        return true;
    }
    if (rectHit(x, y, 322, 366, 74, 56)) {
        _passBuf[0] = '\0';
        return true;
    }
    return false;
}

void WifiApp::render(Canvas &c, const ColorTheme &theme, const ThemeManager &themes) {
    if (_html.active()) {
        _html.render(c, theme);
    } else if (_kbOpen) {
        renderKeyboard(c, theme);
    } else {
        renderMain(c, theme, themes);
    }
}

void WifiApp::runWebSelfTest() {
    Serial.println("=== WIFI HTML CONTROL SELF-TEST (WEBTEST) ===");
    bool parseOk = CgbHtmlControl::runParseSelfTest();
    Serial.printf("[TEST] WifiApp HTML path wired: OK (htmlActive=%d)\n", _html.active() ? 1 : 0);
    Serial.printf("[TEST] OVERALL: %s\n", parseOk ? "PASS" : "FAIL");
    Serial.println("=== WIFI HTML CONTROL SELF-TEST DONE ===");
}

void WifiApp::renderMain(Canvas &c, const ColorTheme &theme, const ThemeManager &themes) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);
    const uint16_t cActive  = Canvas::rgbScaled(theme.primary, 38);

    // Top control buttons (y=88..134)
    c.fillChamferRect(20, 88, 114, 44, 9, _enabled ? cPrimary : cSurface);
    c.drawChamferRect(20, 88, 114, 44, 9, 2, cPrimary);
    c.drawTextCentered(77, 103, _enabled ? "WIFI:ON" : "WIFI:OFF", 2, _enabled ? 0x0000 : cPrimary, 1);

    c.fillChamferRect(144, 88, 110, 44, 9, _scanning ? cActive : cSurface);
    c.drawChamferRect(144, 88, 110, 44, 9, 2, _enabled ? cPrimary : cDim);
    c.drawTextCentered(199, 103, _scanning ? "SCAN..." : "SCAN", 2, _enabled ? cPrimary : cDim, 1);

    bool connected = _enabled && (WiFi.status() == WL_CONNECTED);
    bool softApUi = connected && (isSoftApLikeLink() || _htmlProbeFailed || _joinIsCgbDevice || _htmlProbePending);
    c.fillChamferRect(264, 88, 126, 44, 9, connected ? cActive : cSurface);
    c.drawChamferRect(264, 88, 126, 44, 9, 2, connected ? cPrimary : cDim);
    const char *rightLbl = "SYNC NTP";
    if (_ntpSyncing) rightLbl = "NTP...";
    else if (softApUi) rightLbl = _htmlProbePending ? "PROBE.." : "HTML";
    c.drawTextCentered(327, 103, rightLbl, 2, connected ? cPrimary : cDim, 1);

    // Status Card (y=142..184) — never hide SoftAP probe errors behind IP-only text
    c.fillChamferRect(20, 142, 370, 42, 8, cSurface);
    c.drawChamferRect(20, 142, 370, 42, 8, 1, cBorder);
    if (_htmlProbePending || _htmlProbeFailed || _ntpSyncing || !connected) {
        c.drawText(32, 156, _statusMsg, 2, cPrimary, 1);
    } else if (connected) {
        IPAddress ip = WiFi.localIP();
        char ipBuf[44];
        snprintf(ipBuf, sizeof(ipBuf), "OK %.14s (%u.%u.%u.%u)",
                 WiFi.SSID().c_str(), ip[0], ip[1], ip[2], ip[3]);
        c.drawText(32, 156, ipBuf, 2, cPrimary, 1);
    } else {
        c.drawText(32, 156, _statusMsg, 2, cPrimary, 1);
    }

    // Network list (4 per page, y=194..434)
    if (!_enabled) {
        c.drawTextCentered(205, 290, "RADIO OFF (BATTERY SAVER)", 2, cDim, 1);
        c.drawTextCentered(205, 322, "TAP WIFI:OFF TO ENABLE", 2, cMid, 1);
    } else if (_netCount == 0) {
        c.drawTextCentered(205, 298, _scanning ? "SCANNING 2.4GHZ CH 1-13..." : "NO NETWORKS FOUND", 2, cMid, 1);
        if (!_scanning) {
            c.drawTextCentered(205, 328, "TAP SCAN TO RETRY", 2, cDim, 1);
        }
    } else {
        for (int row = 0; row < 4; ++row) {
            int idx = _page * 4 + row;
            if (idx >= _netCount) break;
            int ry = 194 + row * 60;
            bool isCur = connected && (WiFi.SSID() == _nets[idx].ssid);
            bool isCgb = isCgbDeviceSsid(_nets[idx].ssid);

            c.fillChamferRect(20, ry, 370, 54, 10, isCur ? cActive : cSurface);
            c.drawChamferRect(20, ry, 370, 54, 10, isCur ? 2 : 1, isCur ? cPrimary : cBorder);

            char ssidShort[21];
            strncpy(ssidShort, _nets[idx].ssid[0] ? _nets[idx].ssid : "<HIDDEN>", 20);
            ssidShort[20] = '\0';
            c.drawText(32, ry + 10, ssidShort, 2, cPrimary, 1);

            char meta[40];
            snprintf(meta, sizeof(meta), "CH%-2ld %ldDBM %s%s",
                     static_cast<long>(_nets[idx].channel),
                     static_cast<long>(_nets[idx].rssi),
                     _nets[idx].encrypted ? "WPA" : "OPEN",
                     isCgb ? " HTML" : "");
            c.drawText(32, ry + 34, meta, 1, isCgb ? cMid : cDim, 1);

            drawRssiBars(c, 348, ry + 18, _nets[idx].rssi, cPrimary, cDim);
        }
    }

    // Bottom Timezone + Page controls (y=446..488)
    c.fillChamferRect(20, 446, 76, 42, 8, cSurface);
    c.drawChamferRect(20, 446, 76, 42, 8, 1, cBorder);
    c.drawTextCentered(58, 460, "TZ-", 2, cPrimary, 1);

    char tzStr[20];
    snprintf(tzStr, sizeof(tzStr), "UTC%+d", themes.utcOffsetHours());
    c.drawTextCentered(160, 460, tzStr, 2, cPrimary, 1);

    c.fillChamferRect(224, 446, 76, 42, 8, cSurface);
    c.drawChamferRect(224, 446, 76, 42, 8, 1, cBorder);
    c.drawTextCentered(262, 460, "TZ+", 2, cPrimary, 1);

    int pages = (_netCount > 0) ? ((_netCount + 3) / 4) : 1;
    char pgStr[12];
    snprintf(pgStr, sizeof(pgStr), "%d/%d", _page + 1, pages);
    c.fillChamferRect(310, 446, 80, 42, 8, cSurface);
    c.drawChamferRect(310, 446, 80, 42, 8, 1, cBorder);
    c.drawTextCentered(350, 460, pgStr, 2, cMid, 1);
}

void WifiApp::renderKeyboard(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    // Top bar: BACK | SSID | JOIN
    c.fillChamferRect(16, 20, 92, 42, 8, cSurface);
    c.drawChamferRect(16, 20, 92, 42, 8, 2, cBorder);
    c.drawTextCentered(62, 34, "BACK", 2, cPrimary, 1);

    c.drawTextCentered(202, 34, "PASSWORD", 2, cMid, 1);

    c.fillChamferRect(296, 20, 98, 42, 8, cPrimary);
    c.drawTextCentered(345, 34, "JOIN", 2, 0x0000, 1);

    // SSID + Password Input box (y=74..162)
    c.fillChamferRect(16, 74, 378, 88, 10, cSurface);
    c.drawChamferRect(16, 74, 378, 88, 10, 2, cPrimary);
    char hdr[40];
    snprintf(hdr, sizeof(hdr), "NET: %.24s", _targetSsid);
    c.drawText(28, 86, hdr, 2, cMid, 1);

    // Show tail of password + cursor
    size_t bl = strlen(_passBuf);
    const char *vis = (bl > 24) ? (_passBuf + bl - 24) : _passBuf;
    char disp[32];
    snprintf(disp, sizeof(disp), "%s_", vis);
    c.drawText(28, 122, disp, 2, cPrimary, 1);

    // 3 Keyboard rows
    for (int r = 0; r < 3; ++r) {
        const char *rowStr = kKbRows[_kbPage][r];
        int len = static_cast<int>(strlen(rowStr));
        int ry = 178 + r * 62;
        int kw = (len == 10) ? 36 : 40;
        int gap = 3;
        int totalW = len * kw + (len - 1) * gap;
        int startX = (410 - totalW) / 2;
        for (int col = 0; col < len; ++col) {
            int kx = startX + col * (kw + gap);
            c.fillChamferRect(kx, ry, kw, 54, 6, cSurface);
            c.drawChamferRect(kx, ry, kw, 54, 6, 1, cBorder);
            char ch[2] = {rowStr[col], '\0'};
            c.drawTextCentered(kx + kw / 2, ry + 20, ch, 2, cPrimary, 1);
        }
    }

    // Bottom control row
    static const char *kModeLbl[3] = {"abc", "ABC", "123"};
    c.fillChamferRect(14, 366, 92, 56, 8, Canvas::rgbScaled(theme.primary, 36));
    c.drawChamferRect(14, 366, 92, 56, 8, 2, cPrimary);
    c.drawTextCentered(60, 386, kModeLbl[_kbPage], 2, cPrimary, 1);

    c.fillChamferRect(112, 366, 116, 56, 8, cSurface);
    c.drawChamferRect(112, 366, 116, 56, 8, 1, cBorder);
    c.drawTextCentered(170, 386, "SPACE", 2, cPrimary, 1);

    c.fillChamferRect(234, 366, 82, 56, 8, cSurface);
    c.drawChamferRect(234, 366, 82, 56, 8, 1, cBorder);
    c.drawTextCentered(275, 386, "DEL", 2, cPrimary, 1);

    c.fillChamferRect(322, 366, 74, 56, 8, cSurface);
    c.drawChamferRect(322, 366, 74, 56, 8, 1, cBorder);
    c.drawTextCentered(359, 386, "CLR", 2, cDim, 1);

    c.drawTextCentered(205, 446, "TAP JOIN TO CONNECT & SAVE", 1, cDim, 1);
}

// ============================================================================
// 2. GpsApp (Real U-Blox GNSS UART1 @ 38400, Non-blocking NMEA Parser)
// ============================================================================
GpsApp::GpsApp() {}

bool GpsApp::update(HardwareManager &hw) {
    if (!hw.isGpsPowered()) return false;

    // Drain up to 512 bytes per frame without ever blocking UI
    int budget = 512;
    while (Serial1.available() > 0 && budget-- > 0) {
        int ch = Serial1.read();
        if (ch >= 0) feedByte(static_cast<char>(ch));
    }

    const uint32_t now = millis();
    if (now - _lastRenderTickMs >= 500) {
        _lastRenderTickMs = now;
        return true;
    }
    return false;
}

void GpsApp::feedByte(char ch) {
    if (ch == '$') {
        _lineLen = 0;
        _lineBuf[_lineLen++] = ch;
        return;
    }
    if (ch == '\r' || ch == '\n') {
        if (_lineLen > 6 && _lineBuf[0] == '$') {
            _lineBuf[_lineLen] = '\0';
            parseSentence(_lineBuf);
        }
        _lineLen = 0;
        return;
    }
    if (_lineLen > 0 && _lineLen < static_cast<int>(sizeof(_lineBuf)) - 1) {
        _lineBuf[_lineLen++] = ch;
    }
}

void GpsApp::parseSentence(const char *line) {
    const char *star = strchr(line, '*');
    if (star && star[1] && star[2]) {
        uint8_t calc = 0;
        for (const char *p = line + 1; p < star; ++p) {
            calc ^= static_cast<uint8_t>(*p);
        }
        uint8_t expected = static_cast<uint8_t>(strtoul(star + 1, nullptr, 16));
        if (calc != expected) return;
    }

    char copy[128];
    strncpy(copy, line, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';
    char *s = strchr(copy, '*');
    if (s) *s = '\0';

    char *fields[20];
    int nf = 0;
    char *p = copy;
    while (nf < 20) {
        fields[nf++] = p;
        char *comma = strchr(p, ',');
        if (!comma) break;
        *comma = '\0';
        p = comma + 1;
    }
    if (nf < 4 || strlen(fields[0]) < 6) return;

    _sentencesOk++;
    _lastSentenceMs = millis();

    const char *type = fields[0] + 3; // GGA, RMC, GSA, VTG

    if (strcmp(type, "GGA") == 0 && nf >= 10) {
        if (strlen(fields[1]) >= 6) {
            _utcHr  = static_cast<uint8_t>((fields[1][0] - '0') * 10 + (fields[1][1] - '0'));
            _utcMin = static_cast<uint8_t>((fields[1][2] - '0') * 10 + (fields[1][3] - '0'));
            _utcSec = static_cast<uint8_t>((fields[1][4] - '0') * 10 + (fields[1][5] - '0'));
            _hasUtcTime = true;
        }
        int qual = atoi(fields[6]);
        _sats = atoi(fields[7]);
        if (fields[8][0]) _hdop = static_cast<float>(atof(fields[8]));
        if (qual > 0 && fields[2][0] && fields[4][0]) {
            _lat = parseNmeaCoord(fields[2], fields[3][0]);
            _lon = parseNmeaCoord(fields[4], fields[5][0]);
            if (fields[9][0]) _altM = static_cast<float>(atof(fields[9]));
            if (_fixType < 2) _fixType = 2;
        } else if (qual == 0) {
            _fixType = 0;
        }
    } else if (strcmp(type, "GSA") == 0 && nf >= 3) {
        int ft = atoi(fields[2]);
        if (ft >= 1 && ft <= 3) {
            _fixType = static_cast<uint8_t>(ft == 1 ? 0 : ft);
        }
    } else if (strcmp(type, "RMC") == 0 && nf >= 10) {
        if (strlen(fields[1]) >= 6) {
            _utcHr  = static_cast<uint8_t>((fields[1][0] - '0') * 10 + (fields[1][1] - '0'));
            _utcMin = static_cast<uint8_t>((fields[1][2] - '0') * 10 + (fields[1][3] - '0'));
            _utcSec = static_cast<uint8_t>((fields[1][4] - '0') * 10 + (fields[1][5] - '0'));
            _hasUtcTime = true;
        }
        _rmcValid = (fields[2][0] == 'A');
        if (_rmcValid && fields[3][0] && fields[5][0]) {
            _lat = parseNmeaCoord(fields[3], fields[4][0]);
            _lon = parseNmeaCoord(fields[5], fields[6][0]);
            if (fields[7][0]) _speedKmh = static_cast<float>(atof(fields[7]) * 1.852);
            if (_fixType < 2) _fixType = 2;
        }
        if (strlen(fields[9]) >= 6) {
            _utcDay  = static_cast<uint8_t>((fields[9][0] - '0') * 10 + (fields[9][1] - '0'));
            _utcMon  = static_cast<uint8_t>((fields[9][2] - '0') * 10 + (fields[9][3] - '0'));
            _utcYear = static_cast<uint16_t>(2000 + (fields[9][4] - '0') * 10 + (fields[9][5] - '0'));
            if (_utcYear >= 2024 && _utcMon >= 1 && _utcMon <= 12 && _utcDay >= 1 && _utcDay <= 31) {
                _hasUtcDate = true;
            }
        }
    } else if (strcmp(type, "VTG") == 0 && nf >= 8) {
        if (fields[7][0]) {
            _speedKmh = static_cast<float>(atof(fields[7]));
        }
    }
}

void GpsApp::syncRtcFromGps(HardwareManager &hw, const ThemeManager &themes) {
    if (!_hasUtcTime || !_hasUtcDate) {
        snprintf(_syncMsg, sizeof(_syncMsg), "WAIT FOR GPS TIME");
        _syncMsgUntilMs = millis() + 2500;
        return;
    }
    int64_t days = daysFromCivil(_utcYear, _utcMon, _utcDay);
    int64_t utcEpoch = days * 86400LL + _utcHr * 3600LL + _utcMin * 60LL + _utcSec;
    hw.applyUtcEpochToRtc(utcEpoch, themes.utcOffsetHours());
    WatchTime wt = hw.getTime();
    snprintf(_syncMsg, sizeof(_syncMsg), "RTC SET %02u:%02u:%02u", wt.hour, wt.minute, wt.second);
    _syncMsgUntilMs = millis() + 3500;
}

bool GpsApp::handleTouch(const TouchEvent &ev, HardwareManager &hw, ThemeManager &themes) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        return true;
    }
    if (ev.type != GestureType::TAP) return false;

    const int x = ev.x, y = ev.y;

    // Header ESC
    if (rectHit(x, y, 12, 16, 100, 56)) {
        return true;
    }

    // Top buttons (y=90..138): GPS ON/OFF | SYNC RTC
    if (rectHit(x, y, 24, 90, 174, 48)) {
        bool next = !hw.isGpsPowered();
        hw.setGpsPower(next);
        if (!next) {
            _fixType = 0;
            _sats = 0;
            _rmcValid = false;
        } else {
            _sentencesOk = 0;
            _lineLen = 0;
        }
        return false;
    }
    if (rectHit(x, y, 212, 90, 174, 48)) {
        syncRtcFromGps(hw, themes);
        return false;
    }

    // Timezone adjust at bottom (y=436..480)
    if (rectHit(x, y, 24, 436, 80, 44)) {
        themes.setUtcOffsetHours(themes.utcOffsetHours() - 1);
        return false;
    }
    if (rectHit(x, y, 306, 436, 80, 44)) {
        themes.setUtcOffsetHours(themes.utcOffsetHours() + 1);
        return false;
    }
    return false;
}

void GpsApp::render(Canvas &c, const ColorTheme &theme, const ThemeManager &themes, const HardwareManager &hw) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    const bool on = hw.isGpsPowered();

    // Top control buttons: GPS ON/OFF | SYNC RTC
    c.fillChamferRect(24, 90, 174, 48, 10, on ? cPrimary : cSurface);
    c.drawChamferRect(24, 90, 174, 48, 10, 2, cPrimary);
    c.drawTextCentered(111, 107, on ? "GPS: ON" : "GPS: OFF", 2, on ? 0x0000 : cPrimary, 1);

    bool canSync = on && _hasUtcTime && _hasUtcDate;
    c.fillChamferRect(212, 90, 174, 48, 10, canSync ? Canvas::rgbScaled(theme.primary, 38) : cSurface);
    c.drawChamferRect(212, 90, 174, 48, 10, 2, canSync ? cPrimary : cDim);
    c.drawTextCentered(299, 107, "SYNC RTC", 2, canSync ? cPrimary : cDim, 1);

    // Fix & Satellite telemetry card (y=152..236)
    c.fillChamferRect(24, 152, 362, 82, 12, cSurface);
    c.drawChamferRect(24, 152, 362, 82, 12, 2, cBorder);

    const char *fixLabel = "OFF";
    if (on) {
        if (_fixType == 3) fixLabel = "3D FIX";
        else if (_fixType == 2) fixLabel = "2D FIX";
        else fixLabel = "NO FIX";
    }
    c.drawText(40, 166, "FIX:", 2, cDim, 1);
    c.drawText(98, 166, fixLabel, 2, (_fixType >= 2) ? cPrimary : cMid, 1);

    char satBuf[24];
    snprintf(satBuf, sizeof(satBuf), "SATS: %d", on ? _sats : 0);
    c.drawTextRight(370, 166, satBuf, 2, cPrimary, 1);

    char nmeaBuf[44];
    if (on) {
        snprintf(nmeaBuf, sizeof(nmeaBuf), "NMEA RX: %lu  HDOP: %.1f",
                 static_cast<unsigned long>(_sentencesOk), _hdop);
    } else {
        snprintf(nmeaBuf, sizeof(nmeaBuf), "BLDO1 3.3V OFF (TAP GPS:OFF)");
    }
    c.drawText(40, 202, nmeaBuf, 2, cMid, 1);

    // Coordinates & Motion card (y=246..422)
    c.fillChamferRect(24, 246, 362, 176, 12, cSurface);
    c.drawChamferRect(24, 246, 362, 176, 12, 2, cBorder);

    char latStr[36], lonStr[36], altSpd[44], utcStr[40];
    if (on && _fixType >= 2) {
        snprintf(latStr, sizeof(latStr), "LAT: %.6f %c", fabs(_lat), _lat >= 0 ? 'N' : 'S');
        snprintf(lonStr, sizeof(lonStr), "LON: %.6f %c", fabs(_lon), _lon >= 0 ? 'E' : 'W');
        snprintf(altSpd, sizeof(altSpd), "ALT: %.1fM   SPD: %.1fKM/H", _altM, _speedKmh);
    } else {
        snprintf(latStr, sizeof(latStr), "LAT: --.------");
        snprintf(lonStr, sizeof(lonStr), "LON: ---.------");
        snprintf(altSpd, sizeof(altSpd), "ALT: ---M    SPD: --.-KM/H");
    }

    if (on && _hasUtcTime) {
        if (_hasUtcDate) {
            snprintf(utcStr, sizeof(utcStr), "UTC: %02u:%02u:%02u %02u.%02u.%04u",
                     _utcHr, _utcMin, _utcSec, _utcDay, _utcMon, _utcYear);
        } else {
            snprintf(utcStr, sizeof(utcStr), "UTC: %02u:%02u:%02u", _utcHr, _utcMin, _utcSec);
        }
    } else {
        snprintf(utcStr, sizeof(utcStr), "UTC: --:--:--");
    }

    c.drawText(40, 264, latStr, 2, cPrimary, 1);
    c.drawText(40, 298, lonStr, 2, cPrimary, 1);
    c.drawHLine(40, 326, 330, Canvas::rgbScaled(theme.primary, 50));
    c.drawText(40, 340, altSpd, 2, cMid, 1);
    c.drawText(40, 376, utcStr, 2, cMid, 1);

    if (_syncMsg[0] && static_cast<int32_t>(_syncMsgUntilMs - millis()) > 0) {
        c.drawTextCentered(205, 400, _syncMsg, 1, cPrimary, 1);
    }

    // Bottom Timezone selector for GPS -> RTC sync (y=436..480)
    c.fillChamferRect(24, 436, 80, 44, 9, cSurface);
    c.drawChamferRect(24, 436, 80, 44, 9, 2, cBorder);
    c.drawTextCentered(64, 450, "-1H", 2, cPrimary, 1);

    char tzBuf[24];
    snprintf(tzBuf, sizeof(tzBuf), "TZ: UTC%+d", themes.utcOffsetHours());
    c.drawTextCentered(205, 450, tzBuf, 2, cPrimary, 1);

    c.fillChamferRect(306, 436, 80, 44, 9, cSurface);
    c.drawChamferRect(306, 436, 80, 44, 9, 2, cBorder);
    c.drawTextCentered(346, 450, "+1H", 2, cPrimary, 1);
}

// ============================================================================
// 3. Shared SX1262 Hardware Controller (Supports LoRa + FSK + CW Switching)
// ============================================================================
Sx1262Driver::Sx1262Driver() {}

bool Sx1262Driver::ensureHardwareObjects(HardwareManager &hw) {
    if (!hw.setLoraPower(true)) {
        _lastErr = -999;
        return false;
    }
    if (!_mod) {
        _mod = new Module(BoardConfig::PIN_LORA_CS,
                          BoardConfig::PIN_LORA_IRQ,
                          BoardConfig::PIN_LORA_RST,
                          BoardConfig::PIN_LORA_BUSY,
                          SPI);
        _radio = new SX1262(_mod);
    }
    return true;
}

bool Sx1262Driver::powerOnAndInit(HardwareManager &hw, float freqMhz, float bwKhz,
                                  uint8_t sf, int8_t powerDbm) {
    if (_ready && hw.isLoraPowered() && _modem == Modem::LORA) {
        return configureLoRa(freqMhz, bwKhz, sf, powerDbm);
    }

    if (!ensureHardwareObjects(hw)) return false;

    static const float kTcxoTries[3] = {1.8f, 1.6f, 0.0f};
    int st = RADIOLIB_ERR_UNKNOWN;
    for (float tv : kTcxoTries) {
        st = _radio->begin(freqMhz, bwKhz, sf, 7, 0x12, powerDbm, 8, tv, false);
        if (st == RADIOLIB_ERR_NONE) {
            _tcxoVolts = tv;
            break;
        }
    }

    _lastErr = st;
    if (st != RADIOLIB_ERR_NONE) {
        Serial.printf("[LORA] SX1262 LoRa init FAILED (err=%d)\n", st);
        _ready = false;
        _modem = Modem::NONE;
        return false;
    }

    _radio->setDio2AsRfSwitch(true);
    _radio->setCurrentLimit(140.0f);
    _radio->setCRC(true);
    _radio->setPacketReceivedAction(loraDio1Isr);

    _ready = true;
    _modem = Modem::LORA;
    Serial.printf("[LORA] SX1262 LoRa OK @ %.2f MHz BW=%.0f SF=%u PWR=%ddBm\n",
                  freqMhz, bwKhz, sf, powerDbm);
    return true;
}

bool Sx1262Driver::initFsk(HardwareManager &hw, float freqMhz, int8_t powerDbm) {
    if (!ensureHardwareObjects(hw)) return false;

    _radio->clearPacketReceivedAction();
    static const float kTcxoTries[3] = {1.8f, 1.6f, 0.0f};
    int st = RADIOLIB_ERR_UNKNOWN;
    for (float tv : kTcxoTries) {
        st = _radio->beginFSK(freqMhz, 4.8f, 25.0f, 156.2f, powerDbm, 16, tv, false);
        if (st == RADIOLIB_ERR_NONE) {
            _tcxoVolts = tv;
            break;
        }
    }

    _lastErr = st;
    if (st != RADIOLIB_ERR_NONE) {
        Serial.printf("[RF] SX1262 FSK init FAILED (err=%d)\n", st);
        _ready = false;
        _modem = Modem::NONE;
        return false;
    }

    _radio->setDio2AsRfSwitch(true);
    _radio->setCurrentLimit(140.0f);
    _ready = true;
    _modem = Modem::FSK;
    Serial.printf("[RF] SX1262 FSK OK @ %.2f MHz PWR=%ddBm\n", freqMhz, powerDbm);
    return true;
}

void Sx1262Driver::powerOff(HardwareManager &hw) {
    if (_radio && _ready) {
        _radio->clearPacketReceivedAction();
        _radio->standby();
        _radio->sleep(false);
    }
    _ready = false;
    _modem = Modem::NONE;
    s_loraDio1Flag = false;
    hw.setLoraPower(false);
}

bool Sx1262Driver::configureLoRa(float freqMhz, float bwKhz, uint8_t sf, int8_t powerDbm) {
    if (!_ready || !_radio || _modem != Modem::LORA) return false;
    _radio->standby();
    int s1 = _radio->setFrequency(freqMhz);
    int s2 = _radio->setBandwidth(bwKhz);
    int s3 = _radio->setSpreadingFactor(sf);
    int s4 = _radio->setOutputPower(powerDbm);
    _lastErr = (s1 != RADIOLIB_ERR_NONE) ? s1
             : (s2 != RADIOLIB_ERR_NONE) ? s2
             : (s3 != RADIOLIB_ERR_NONE) ? s3 : s4;
    return _lastErr == RADIOLIB_ERR_NONE;
}

bool Sx1262Driver::startRxListen() {
    if (!_ready || !_radio) return false;
    s_loraDio1Flag = false;
    _radio->setPacketReceivedAction(loraDio1Isr);
    _lastErr = _radio->startReceive();
    return _lastErr == RADIOLIB_ERR_NONE;
}

bool Sx1262Driver::consumeDio1Irq() {
    if (s_loraDio1Flag) {
        s_loraDio1Flag = false;
        return true;
    }
    return false;
}

// ============================================================================
// 4. LoraApp (Full Custom Text Messaging: Compose Keyboard + Continuous RX)
// ============================================================================
namespace {
struct ModemPreset {
    const char *label;
    uint8_t sf;
    float bw;
};
static const ModemPreset kModemPresets[5] = {
    {"SF7/125K",  7, 125.0f},
    {"SF9/125K",  9, 125.0f},
    {"SF11/125K", 11, 125.0f},
    {"SF7/250K",  7, 250.0f},
    {"SF12/125K", 12, 125.0f},
};
} // namespace

LoraApp::LoraApp(Sx1262Driver &drv) : _drv(drv) {}

void LoraApp::onEnter(HardwareManager &hw) {
    _kbOpen = false;
    if (_drv.isReady() && hw.isLoraPowered()) {
        const ModemPreset &mp = kModemPresets[_modemPreset];
        if (!_radioAllowed) {
            _rxListening = false;
            snprintf(_status, sizeof(_status), "LORA WAIT OFF IN PROCESSES");
        } else if (_drv.powerOnAndInit(hw, _freqMhz, mp.bw, mp.sf, 14)) {
            _rxListening = true;
            _drv.startRxListen();
            snprintf(_status, sizeof(_status), "RX LIVE %.1fM", _freqMhz);
        } else {
            _rxListening = false;
            snprintf(_status, sizeof(_status), "SX1262 ERR %d", _drv.lastErr());
        }
    } else {
        _rxListening = false;
        snprintf(_status, sizeof(_status), "OFF (TAP PWR OR SEND)");
    }
}

void LoraApp::onExit(HardwareManager &hw) {
    _kbOpen = false;
    if (_rxListening || hw.isLoraPowered()) {
        _drv.powerOff(hw);
        _rxListening = false;
        snprintf(_status, sizeof(_status), "RADIO OFF");
        Serial.println("[LORA] onExit → SX1262 power OFF");
    }
}

void LoraApp::applyConfig(HardwareManager &hw) {
    if (!_radioAllowed || !_drv.isReady()) return;
    const ModemPreset &mp = kModemPresets[_modemPreset];
    if (_drv.powerOnAndInit(hw, _freqMhz, mp.bw, mp.sf, 14)) {
        _rxListening = true;
        _drv.startRxListen();
        snprintf(_status, sizeof(_status), "RX LIVE %.1fM", _freqMhz);
    } else {
        snprintf(_status, sizeof(_status), "CFG ERR %d", _drv.lastErr());
    }
}

void LoraApp::pushMsg(bool isTx, const WatchTime &wt, const char *text, float rssi, float snr) {
    for (int i = MAX_MSGS - 1; i > 0; --i) {
        _msgs[i] = _msgs[i - 1];
    }
    if (_msgCount < MAX_MSGS) _msgCount++;

    _msgs[0].isTx   = isTx;
    _msgs[0].hour   = wt.hour;
    _msgs[0].minute = wt.minute;
    _msgs[0].rssi   = rssi;
    _msgs[0].snr    = snr;
    strncpy(_msgs[0].text, text, sizeof(_msgs[0].text) - 1);
    _msgs[0].text[sizeof(_msgs[0].text) - 1] = '\0';
    _scrollPage = 0;
}

void LoraApp::sendMessage(HardwareManager &hw, const char *text) {
    if (!text || !*text) return;
    if (!_radioAllowed) {
        snprintf(_status, sizeof(_status), "LORA WAIT OFF IN PROCESSES");
        return;
    }

    const ModemPreset &mp = kModemPresets[_modemPreset];
    if (!_drv.isReady() || _drv.modem() != Sx1262Driver::Modem::LORA) {
        if (!_drv.powerOnAndInit(hw, _freqMhz, mp.bw, mp.sf, 14)) {
            snprintf(_status, sizeof(_status), "SX1262 ERR %d", _drv.lastErr());
            return;
        }
    }

    _drv.radio()->clearPacketReceivedAction();
    int st = _drv.radio()->transmit(text);

    // Always immediately resume continuous non-blocking RX after TX
    _rxListening = true;
    _drv.startRxListen();

    WatchTime wt = hw.getTime();
    if (st == RADIOLIB_ERR_NONE) {
        _txCount++;
        pushMsg(true, wt, text, 0.0f, 0.0f);
        snprintf(_status, sizeof(_status), "TX OK -> RX LIVE");
        Serial.printf("[LORA] TX OK @ %.1fMHz: \"%s\"\n", _freqMhz, text);
    } else {
        snprintf(_status, sizeof(_status), "TX ERR %d", st);
        Serial.printf("[LORA] TX ERR %d\n", st);
    }
}

bool LoraApp::update(HardwareManager &hw) {
    if (!_drv.isReady() || !_rxListening || _drv.modem() != Sx1262Driver::Modem::LORA) return false;
    if (!_drv.consumeDio1Irq()) return false;

    uint8_t buf[64];
    size_t len = _drv.radio()->getPacketLength();
    if (len == 0 || len > sizeof(buf) - 1) len = sizeof(buf) - 1;
    int st = _drv.radio()->readData(buf, len);
    float rssi = _drv.radio()->getRSSI();
    float snr  = _drv.radio()->getSNR();
    _drv.startRxListen();

    if (st == RADIOLIB_ERR_NONE || st == RADIOLIB_ERR_CRC_MISMATCH) {
        _rxCount++;
        char rendered[49];
        bool ascii = true;
        for (size_t i = 0; i < len; ++i) {
            if (buf[i] < 0x20 || buf[i] > 0x7E) { ascii = false; break; }
        }
        if (ascii && len > 0) {
            size_t cp = (len < sizeof(rendered) - 1) ? len : (sizeof(rendered) - 1);
            memcpy(rendered, buf, cp);
            rendered[cp] = '\0';
        } else {
            size_t maxB = len < 14 ? len : 14;
            rendered[0] = '\0';
            for (size_t i = 0; i < maxB; ++i) {
                snprintf(rendered + i * 3, 4, "%02X ", buf[i]);
            }
        }
        WatchTime wt = hw.getTime();
        pushMsg(false, wt, rendered, rssi, snr);
        snprintf(_status, sizeof(_status), "RX #%lu %.0fDBM",
                 static_cast<unsigned long>(_rxCount), rssi);
        Serial.printf("[LORA] RX #%lu (%.0fdBm SNR %.1f): %s\n",
                      static_cast<unsigned long>(_rxCount), rssi, snr, rendered);
        return true;
    }
    return false;
}

bool LoraApp::handleTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (_kbOpen) {
        if (ev.type == GestureType::SWIPE_RIGHT) {
            _kbOpen = false;
            return false;
        }
        if (ev.type == GestureType::TAP) {
            handleKeyboardTouch(ev.x, ev.y, hw);
        }
        return false;
    }

    if (ev.type == GestureType::SWIPE_RIGHT) {
        return true;
    }
    if (ev.type != GestureType::TAP) return false;
    const int x = ev.x, y = ev.y;

    // Header ESC
    if (rectHit(x, y, 12, 16, 100, 56)) {
        return true;
    }

    // Row 1 (y=84..122): PWR | 433 | 868 | 915
    if (rectHit(x, y, 18, 84, 114, 38)) {
        if (_drv.isReady()) {
            _rxListening = false;
            _drv.powerOff(hw);
            snprintf(_status, sizeof(_status), "RADIO OFF");
        } else if (!_radioAllowed) {
            snprintf(_status, sizeof(_status), "LORA WAIT OFF IN PROCESSES");
        } else {
            const ModemPreset &mp = kModemPresets[_modemPreset];
            if (_drv.powerOnAndInit(hw, _freqMhz, mp.bw, mp.sf, 14)) {
                _rxListening = true;
                _drv.startRxListen();
                snprintf(_status, sizeof(_status), "RX LIVE %.1fM", _freqMhz);
            } else {
                snprintf(_status, sizeof(_status), "SX1262 ERR %d", _drv.lastErr());
            }
        }
        return false;
    }

    static const float kBands[3] = {433.0f, 868.0f, 915.0f};
    for (int i = 0; i < 3; ++i) {
        if (rectHit(x, y, 140 + i * 86, 84, 80, 38)) {
            _freqMhz = kBands[i];
            applyConfig(hw);
            return false;
        }
    }

    // Row 2 (y=128..162): -.5 | FREQ | +.5 | SF/BW preset
    if (rectHit(x, y, 18, 128, 52, 34)) {
        _freqMhz -= 0.5f;
        if (_freqMhz < 150.0f) _freqMhz = 150.0f;
        applyConfig(hw);
        return false;
    }
    if (rectHit(x, y, 174, 128, 52, 34)) {
        _freqMhz += 0.5f;
        if (_freqMhz > 960.0f) _freqMhz = 960.0f;
        applyConfig(hw);
        return false;
    }
    if (rectHit(x, y, 234, 128, 158, 34)) {
        _modemPreset = (_modemPreset + 1) % 5;
        applyConfig(hw);
        return false;
    }

    // Tap chat feed to page through history if >4 messages
    if (rectHit(x, y, 18, 190, 374, 206)) {
        if (_msgCount > 4) {
            int pages = (_msgCount + 3) / 4;
            _scrollPage = (_scrollPage + 1) % pages;
        }
        return false;
    }

    // Bottom Row A (y=404..444): MSG / COMPOSE | CLR
    if (rectHit(x, y, 18, 404, 276, 40)) {
        _kbPage = 1; // Default uppercase for crisp radio messaging (switchable to abc / 123)
        _kbOpen = true;
        return false;
    }
    if (rectHit(x, y, 302, 404, 90, 40)) {
        _msgCount = 0;
        _scrollPage = 0;
        return false;
    }

    // Bottom Row B (y=450..488): Quick one-tap presets PING | OK | SOS
    if (rectHit(x, y, 18, 450, 118, 38)) {
        char pingBuf[28];
        snprintf(pingBuf, sizeof(pingBuf), "PING #%lu", static_cast<unsigned long>(_txCount + 1));
        sendMessage(hw, pingBuf);
        return false;
    }
    if (rectHit(x, y, 144, 450, 122, 38)) {
        sendMessage(hw, "OK");
        return false;
    }
    if (rectHit(x, y, 274, 450, 118, 38)) {
        sendMessage(hw, "SOS");
        return false;
    }

    return false;
}

bool LoraApp::handleKeyboardTouch(int x, int y, HardwareManager &hw) {
    // Top bar: BACK | SEND
    if (rectHit(x, y, 16, 20, 92, 44)) {
        _kbOpen = false;
        return true;
    }
    if (rectHit(x, y, 296, 20, 98, 44)) {
        _kbOpen = false;
        if (_draftBuf[0] != '\0') {
            sendMessage(hw, _draftBuf);
            _draftBuf[0] = '\0';
        }
        return true;
    }

    // 3 Keyboard rows at y=178, 240, 302
    for (int r = 0; r < 3; ++r) {
        const char *rowStr = kKbRows[_kbPage][r];
        int len = static_cast<int>(strlen(rowStr));
        int ry = 178 + r * 62;
        int kw = (len == 10) ? 36 : 40;
        int gap = 3;
        int totalW = len * kw + (len - 1) * gap;
        int startX = (410 - totalW) / 2;
        if (y >= ry && y < ry + 54) {
            for (int c = 0; c < len; ++c) {
                int kx = startX + c * (kw + gap);
                if (x >= kx && x < kx + kw) {
                    size_t bl = strlen(_draftBuf);
                    if (bl + 1 < sizeof(_draftBuf)) {
                        _draftBuf[bl] = rowStr[c];
                        _draftBuf[bl + 1] = '\0';
                    }
                    return true;
                }
            }
        }
    }

    // Bottom control row y=366..424: MODE | SPACE | DEL | CLR
    if (rectHit(x, y, 14, 366, 92, 56)) {
        _kbPage = (_kbPage + 1) % 3;
        return true;
    }
    if (rectHit(x, y, 112, 366, 116, 56)) {
        size_t bl = strlen(_draftBuf);
        if (bl + 1 < sizeof(_draftBuf)) {
            _draftBuf[bl] = ' ';
            _draftBuf[bl + 1] = '\0';
        }
        return true;
    }
    if (rectHit(x, y, 234, 366, 82, 56)) {
        size_t bl = strlen(_draftBuf);
        if (bl > 0) _draftBuf[bl - 1] = '\0';
        return true;
    }
    if (rectHit(x, y, 322, 366, 74, 56)) {
        _draftBuf[0] = '\0';
        return true;
    }
    return false;
}

void LoraApp::render(Canvas &c, const ColorTheme &theme) {
    if (_kbOpen) {
        renderKeyboard(c, theme);
    } else {
        renderMain(c, theme);
    }
}

void LoraApp::renderMain(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);
    const uint16_t cActive  = Canvas::rgbScaled(theme.primary, 38);

    const bool on = _drv.isReady() && (_drv.modem() == Sx1262Driver::Modem::LORA);

    // Row 1 (y=84..122): PWR | 433 | 868 | 915
    c.fillChamferRect(18, 84, 114, 38, 8, on ? cPrimary : cSurface);
    c.drawChamferRect(18, 84, 114, 38, 8, 2, cPrimary);
    c.drawTextCentered(75, 96, on ? "PWR:ON" : "PWR:OFF", 2, on ? 0x0000 : cPrimary, 1);

    static const char *kBLbl[3] = {"433", "868", "915"};
    static const float kBVal[3] = {433.0f, 868.0f, 915.0f};
    for (int i = 0; i < 3; ++i) {
        int bx = 140 + i * 86;
        bool sel = fabsf(_freqMhz - kBVal[i]) < 5.0f;
        c.fillChamferRect(bx, 84, 80, 38, 7, sel ? cActive : cSurface);
        c.drawChamferRect(bx, 84, 80, 38, 7, sel ? 2 : 1, sel ? cPrimary : cBorder);
        c.drawTextCentered(bx + 40, 96, kBLbl[i], 2, sel ? cPrimary : cMid, 1);
    }

    // Row 2 (y=128..162): -.5 | FREQ | +.5 | SF/BW
    c.fillChamferRect(18, 128, 52, 34, 7, cSurface);
    c.drawChamferRect(18, 128, 52, 34, 7, 1, cBorder);
    c.drawTextCentered(44, 138, "-.5", 2, cPrimary, 1);

    char fStr[16];
    snprintf(fStr, sizeof(fStr), "%.1fM", _freqMhz);
    c.drawTextCentered(122, 138, fStr, 2, cPrimary, 1);

    c.fillChamferRect(174, 128, 52, 34, 7, cSurface);
    c.drawChamferRect(174, 128, 52, 34, 7, 1, cBorder);
    c.drawTextCentered(200, 138, "+.5", 2, cPrimary, 1);

    c.fillChamferRect(234, 128, 158, 34, 7, cSurface);
    c.drawChamferRect(234, 128, 158, 34, 7, 1, cBorder);
    c.drawTextCentered(313, 138, kModemPresets[_modemPreset].label, 2, cPrimary, 1);

    // Status strip (y=168..184)
    c.drawText(20, 170, _status, 1, cPrimary, 1);
    char cntStr[28];
    snprintf(cntStr, sizeof(cntStr), "RX:%lu TX:%lu",
             static_cast<unsigned long>(_rxCount), static_cast<unsigned long>(_txCount));
    c.drawTextRight(390, 170, cntStr, 1, cMid, 1);

    // Middle Chat Feed Card (y=190..396)
    c.fillChamferRect(18, 190, 374, 206, 10, cSurface);
    c.drawChamferRect(18, 190, 374, 206, 10, 2, cBorder);

    int pages = (_msgCount > 0) ? ((_msgCount + 3) / 4) : 1;
    char feedHdr[36];
    snprintf(feedHdr, sizeof(feedHdr), "LORA CHAT LOG (%d/%d)", _scrollPage + 1, pages);
    c.drawText(30, 199, feedHdr, 1, cDim, 1);
    if (on && _rxListening) {
        c.drawTextRight(380, 199, "RX ACTIVE", 1, cPrimary, 1);
    }
    c.drawHLine(28, 212, 354, Canvas::rgbScaled(theme.primary, 48));

    if (_msgCount == 0) {
        c.drawTextCentered(205, 290, on ? "LISTENING FOR MESSAGES..." : "NO MESSAGES YET", 2, cDim, 1);
        c.drawTextCentered(205, 320, "TAP COMPOSE OR PING", 1, cMid, 1);
    } else {
        for (int row = 0; row < 4; ++row) {
            int idx = _scrollPage * 4 + row;
            if (idx >= _msgCount) break;
            const ChatMsg &m = _msgs[idx];
            int ly = 219 + row * 43;

            char meta[44];
            if (m.isTx) {
                snprintf(meta, sizeof(meta), "[TX] %02u:%02u", m.hour, m.minute);
                c.drawText(30, ly, meta, 1, cMid, 1);
            } else {
                snprintf(meta, sizeof(meta), "[RX] %02u:%02u  %.0fDBM  SNR %.1f",
                         m.hour, m.minute, m.rssi, m.snr);
                c.drawText(30, ly, meta, 1, cPrimary, 1);
            }

            char lineTxt[29];
            strncpy(lineTxt, m.text, 28);
            lineTxt[28] = '\0';
            c.drawText(30, ly + 13, lineTxt, 2, m.isTx ? cMid : cPrimary, 1);

            if (row < 3 && (idx + 1) < _msgCount) {
                c.drawHLine(30, ly + 37, 350, Canvas::rgbScaled(theme.primary, 32));
            }
        }
    }

    // Bottom Row A (y=404..444): MSG / COMPOSE | CLR
    c.fillChamferRect(18, 404, 276, 40, 8, cPrimary);
    c.drawTextCentered(156, 417, "COMPOSE MESSAGE", 2, 0x0000, 1);

    c.fillChamferRect(302, 404, 90, 40, 8, cSurface);
    c.drawChamferRect(302, 404, 90, 40, 8, 1, cBorder);
    c.drawTextCentered(347, 417, "CLR", 2, cMid, 1);

    // Bottom Row B (y=450..488): PING | OK | SOS
    c.fillChamferRect(18, 450, 118, 38, 8, cActive);
    c.drawChamferRect(18, 450, 118, 38, 8, 1, cPrimary);
    c.drawTextCentered(77, 462, "PING", 2, cPrimary, 1);

    c.fillChamferRect(144, 450, 122, 38, 8, cActive);
    c.drawChamferRect(144, 450, 122, 38, 8, 1, cPrimary);
    c.drawTextCentered(205, 462, "OK", 2, cPrimary, 1);

    c.fillChamferRect(274, 450, 118, 38, 8, cActive);
    c.drawChamferRect(274, 450, 118, 38, 8, 1, cPrimary);
    c.drawTextCentered(333, 462, "SOS", 2, cPrimary, 1);
}

void LoraApp::renderKeyboard(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    // Top bar: BACK | LORA MSG | SEND
    c.fillChamferRect(16, 20, 92, 42, 8, cSurface);
    c.drawChamferRect(16, 20, 92, 42, 8, 2, cBorder);
    c.drawTextCentered(62, 34, "BACK", 2, cPrimary, 1);

    c.drawTextCentered(202, 34, "LORA MSG", 2, cMid, 1);

    bool hasTxt = (_draftBuf[0] != '\0');
    c.fillChamferRect(296, 20, 98, 42, 8, hasTxt ? cPrimary : cSurface);
    c.drawChamferRect(296, 20, 98, 42, 8, 2, hasTxt ? cPrimary : cDim);
    c.drawTextCentered(345, 34, "SEND", 2, hasTxt ? 0x0000 : cDim, 1);

    // Draft message box (y=74..162)
    c.fillChamferRect(16, 74, 378, 88, 10, cSurface);
    c.drawChamferRect(16, 74, 378, 88, 10, 2, cPrimary);

    char hdr[40];
    snprintf(hdr, sizeof(hdr), "TX %.1fMHZ (%u/48)", _freqMhz, static_cast<unsigned>(strlen(_draftBuf)));
    c.drawText(28, 84, hdr, 1, cMid, 1);

    // Wrap across 2 clean lines of 24 chars
    char line1[26] = {0};
    char line2[26] = {0};
    size_t bl = strlen(_draftBuf);
    if (bl <= 24) {
        snprintf(line1, sizeof(line1), "%s_", _draftBuf);
    } else {
        memcpy(line1, _draftBuf, 24);
        line1[24] = '\0';
        snprintf(line2, sizeof(line2), "%.23s_", _draftBuf + 24);
    }
    c.drawText(28, 104, line1, 2, cPrimary, 1);
    if (line2[0]) {
        c.drawText(28, 132, line2, 2, cPrimary, 1);
    }

    // 3 Keyboard rows
    for (int r = 0; r < 3; ++r) {
        const char *rowStr = kKbRows[_kbPage][r];
        int len = static_cast<int>(strlen(rowStr));
        int ry = 178 + r * 62;
        int kw = (len == 10) ? 36 : 40;
        int gap = 3;
        int totalW = len * kw + (len - 1) * gap;
        int startX = (410 - totalW) / 2;
        for (int col = 0; col < len; ++col) {
            int kx = startX + col * (kw + gap);
            c.fillChamferRect(kx, ry, kw, 54, 6, cSurface);
            c.drawChamferRect(kx, ry, kw, 54, 6, 1, cBorder);
            char ch[2] = {rowStr[col], '\0'};
            c.drawTextCentered(kx + kw / 2, ry + 20, ch, 2, cPrimary, 1);
        }
    }

    // Bottom control row
    static const char *kModeLbl[3] = {"abc", "ABC", "123"};
    c.fillChamferRect(14, 366, 92, 56, 8, Canvas::rgbScaled(theme.primary, 36));
    c.drawChamferRect(14, 366, 92, 56, 8, 2, cPrimary);
    c.drawTextCentered(60, 386, kModeLbl[_kbPage], 2, cPrimary, 1);

    c.fillChamferRect(112, 366, 116, 56, 8, cSurface);
    c.drawChamferRect(112, 366, 116, 56, 8, 1, cBorder);
    c.drawTextCentered(170, 386, "SPACE", 2, cPrimary, 1);

    c.fillChamferRect(234, 366, 82, 56, 8, cSurface);
    c.drawChamferRect(234, 366, 82, 56, 8, 1, cBorder);
    c.drawTextCentered(275, 386, "DEL", 2, cPrimary, 1);

    c.fillChamferRect(322, 366, 74, 56, 8, cSurface);
    c.drawChamferRect(322, 366, 74, 56, 8, 1, cBorder);
    c.drawTextCentered(359, 386, "CLR", 2, cDim, 1);

    c.drawTextCentered(205, 446, "TAP SEND TO TRANSMIT OVER SX1262", 1, cDim, 1);
}

// ============================================================================
// 5. RfScanApp -> Dual-Mode RADIO App (SCAN Spectrum + GEN Signal Generator)
// ============================================================================
namespace {
struct BandSpec {
    const char *label;
    float startMhz;
    float stepMhz;
};
static const BandSpec kScanBands[3] = {
    {"433 MHZ", 430.0f, 0.25f}, // 430.0 .. 437.75 MHz
    {"868 MHZ", 864.0f, 0.25f}, // 864.0 .. 871.75 MHz
    {"915 MHZ", 908.0f, 0.50f}, // 908.0 .. 923.50 MHz
};
static const int8_t kTxPowers[4] = {2, 10, 17, 22};
static const float kGenPresets[4] = {315.0f, 433.92f, 868.0f, 915.0f};
static const char *kGenPresetLabels[4] = {"315.0", "433.92", "868.0", "915.0"};
static const char *kGenModeLabels[4] = {"CW", "FSK", "PULSE", "CHIRP"};
} // namespace

RfScanApp::RfScanApp(Sx1262Driver &drv) : _drv(drv) {
    resetBins();
}

void RfScanApp::resetBins() {
    for (int i = 0; i < BIN_COUNT; ++i) {
        _curRssi[i]  = -125.0f;
        _peakRssi[i] = -125.0f;
    }
    _curBin = 0;
    _globalPeakDbm = -125.0f;
    _globalPeakFreq = binFreq(0);
    _floorDbm = -120.0f;
}

float RfScanApp::binFreq(int idx) const {
    const BandSpec &b = kScanBands[_band];
    return b.startMhz + idx * b.stepMhz;
}

void RfScanApp::onEnter(HardwareManager &hw) {
    _genActive = false;
    _pulseCarrierOn = false;
    if (_tab == Tab::SCAN) {
        if (_drv.isReady() && hw.isLoraPowered()) {
            if (_drv.modem() != Sx1262Driver::Modem::LORA) {
                _drv.powerOnAndInit(hw, binFreq(0), 250.0f, 7, 10);
            }
            if (_drv.radio()) _drv.radio()->clearPacketReceivedAction();
            snprintf(_status, sizeof(_status), "SCANNING %s", kScanBands[_band].label);
        } else {
            snprintf(_status, sizeof(_status), "RADIO OFF (TAP PWR)");
        }
    } else {
        snprintf(_status, sizeof(_status), "GEN STANDBY");
    }
}

void RfScanApp::onExit(HardwareManager &hw) {
    // Safety + Battery: NEVER leave SX1262 transmitting when leaving RADIO app
    if (_genActive) {
        stopGen(hw, true);
    } else if (_drv.isReady() && _drv.radio()) {
        _drv.radio()->standby();
    }
}

void RfScanApp::startGen(HardwareManager &hw) {
    if (!_radioAllowed) {
        _genActive = false;
        snprintf(_status, sizeof(_status), "RADIO RX OFF IN PROCESSES");
        return;
    }
    int8_t pwr = kTxPowers[_txPwrIdx];
    bool ok = false;
    if (_genMode == GenMode::FSK) {
        ok = _drv.initFsk(hw, _genFreqMhz, pwr);
    } else {
        ok = _drv.powerOnAndInit(hw, _genFreqMhz, 125.0f, 9, pwr);
    }
    if (!ok) {
        _genActive = false;
        snprintf(_status, sizeof(_status), "SX1262 ERR %d", _drv.lastErr());
        return;
    }

    SX1262 *r = _drv.radio();
    r->clearPacketReceivedAction();
    r->standby();
    r->setFrequency(_genFreqMhz);
    r->setOutputPower(pwr);

    _genActive = true;
    _genStartMs = millis();
    _genLastTickMs = 0; // trigger immediate first burst/pulse
    _genBurstCount = 0;
    _pulseCarrierOn = false;

    if (_genMode == GenMode::CW) {
        int st = r->transmitDirect(0);
        if (st == RADIOLIB_ERR_NONE) {
            snprintf(_status, sizeof(_status), "CW TX %.2fM %dDBM", _genFreqMhz, pwr);
            Serial.printf("[RF-GEN] CW ON @ %.2f MHz (%d dBm)\n", _genFreqMhz, pwr);
        } else {
            _genActive = false;
            snprintf(_status, sizeof(_status), "CW ERR %d", st);
        }
    } else {
        snprintf(_status, sizeof(_status), "%s TX %.2fM %dDBM",
                 kGenModeLabels[static_cast<int>(_genMode)], _genFreqMhz, pwr);
        Serial.printf("[RF-GEN] %s ON @ %.2f MHz (%d dBm)\n",
                      kGenModeLabels[static_cast<int>(_genMode)], _genFreqMhz, pwr);
    }
}

void RfScanApp::stopGen(HardwareManager &hw, bool powerDown) {
    if (_drv.isReady() && _drv.radio()) {
        _drv.radio()->standby();
    }
    _genActive = false;
    _pulseCarrierOn = false;
    if (powerDown) {
        _drv.powerOff(hw);
        snprintf(_status, sizeof(_status), "TX STOPPED (OFF)");
    } else {
        snprintf(_status, sizeof(_status), "TX STOPPED");
    }
    Serial.println("[RF-GEN] TX STOPPED");
}

void RfScanApp::applyGenParams(HardwareManager &hw) {
    if (_genActive) {
        // Cleanly restart carrier/bursts with the new frequency/mode/power
        stopGen(hw, false);
        startGen(hw);
    }
}

bool RfScanApp::update(HardwareManager &hw) {
    const uint32_t now = millis();

    if (_tab == Tab::GEN) {
        if (!_genActive || !_drv.isReady() || !_drv.radio()) return false;
        SX1262 *r = _drv.radio();

        if (_genMode == GenMode::CW) {
            if (now - _genLastTickMs >= 500) {
                _genLastTickMs = now;
                return true; // refresh elapsed timer
            }
            return false;
        }

        if (_genMode == GenMode::PULSE) {
            uint32_t period = _pulseSlow ? 500 : 200;
            if (_genLastTickMs == 0 || (now - _genLastTickMs >= period)) {
                _genLastTickMs = now;
                _pulseCarrierOn = !_pulseCarrierOn;
                if (_pulseCarrierOn) {
                    r->transmitDirect(0);
                    _genBurstCount++;
                } else {
                    r->standby();
                }
                return true;
            }
            return false;
        }

        if (_genMode == GenMode::FSK) {
            if (_genLastTickMs == 0 || (now - _genLastTickMs >= 350)) {
                _genLastTickMs = now;
                uint8_t frame[16];
                for (int i = 0; i < 16; ++i) {
                    frame[i] = static_cast<uint8_t>((i & 1) ? 0xAA : 0x55);
                }
                frame[0] = 0xC6;
                frame[1] = static_cast<uint8_t>(_genBurstCount & 0xFF);
                r->transmit(frame, sizeof(frame));
                r->standby();
                _genBurstCount++;
                return true;
            }
            return false;
        }

        if (_genMode == GenMode::CHIRP) {
            if (_genLastTickMs == 0 || (now - _genLastTickMs >= 650)) {
                _genLastTickMs = now;
                char msg[28];
                _genBurstCount++;
                snprintf(msg, sizeof(msg), "CGB-CHIRP #%lu", static_cast<unsigned long>(_genBurstCount));
                r->transmit(msg);
                r->standby();
                return true;
            }
            return false;
        }
        return false;
    }

    // SCAN tab: non-blocking 2-bin-per-frame RSSI sweep
    (void)hw;
    if (!_drv.isReady() || _paused) return false;
    if (now - _lastStepMs < 15) return false;
    _lastStepMs = now;

    SX1262 *r = _drv.radio();
    for (int step = 0; step < 2; ++step) {
        float f = binFreq(_curBin);
        r->standby();
        r->setFrequency(f);
        r->startReceive();
        delayMicroseconds(600);
        float rssi = r->getRSSI(false);
        if (rssi < -130.0f) rssi = -130.0f;
        if (rssi > -20.0f)  rssi = -20.0f;

        _curRssi[_curBin] = rssi;
        if (rssi > _peakRssi[_curBin]) {
            _peakRssi[_curBin] = rssi;
        }
        if (rssi > _globalPeakDbm) {
            _globalPeakDbm  = rssi;
            _globalPeakFreq = f;
        }
        _curBin = (_curBin + 1) % BIN_COUNT;
    }

    float sum = 0.0f;
    for (int i = 0; i < BIN_COUNT; ++i) sum += _curRssi[i];
    _floorDbm = sum / BIN_COUNT;
    return true;
}

bool RfScanApp::handleTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        onExit(hw);
        return true;
    }
    if (ev.type != GestureType::TAP) return false;
    const int x = ev.x, y = ev.y;

    // Header ESC
    if (rectHit(x, y, 12, 16, 100, 56)) {
        onExit(hw);
        return true;
    }

    // Top Mode Tabs (y=84..118): SCAN | GEN
    if (rectHit(x, y, 18, 84, 182, 34)) {
        if (_tab != Tab::SCAN) {
            if (_genActive) stopGen(hw, false);
            _tab = Tab::SCAN;
            if (_drv.isReady() && hw.isLoraPowered()) {
                _drv.powerOnAndInit(hw, binFreq(0), 250.0f, 7, 10);
                if (_drv.radio()) _drv.radio()->clearPacketReceivedAction();
                snprintf(_status, sizeof(_status), "SCANNING %s", kScanBands[_band].label);
            } else {
                snprintf(_status, sizeof(_status), "RADIO OFF (TAP PWR)");
            }
        }
        return false;
    }
    if (rectHit(x, y, 210, 84, 182, 34)) {
        if (_tab != Tab::GEN) {
            if (_drv.isReady() && _drv.radio()) {
                _drv.radio()->standby();
            }
            _tab = Tab::GEN;
            snprintf(_status, sizeof(_status), "GEN STANDBY");
        }
        return false;
    }

    if (_tab == Tab::SCAN) {
        return handleScanTouch(x, y, hw);
    }
    return handleGenTouch(x, y, hw);
}

bool RfScanApp::handleScanTouch(int x, int y, HardwareManager &hw) {
    // Controls row (y=126..166): PWR | HOLD/PLAY | BAND | CLR
    if (rectHit(x, y, 16, 126, 90, 40)) {
        if (_drv.isReady()) {
            _drv.powerOff(hw);
            snprintf(_status, sizeof(_status), "RADIO OFF");
        } else if (!_radioAllowed) {
            snprintf(_status, sizeof(_status), "RADIO RX OFF IN PROCESSES");
        } else {
            if (_drv.powerOnAndInit(hw, binFreq(0), 250.0f, 7, 10)) {
                _drv.radio()->clearPacketReceivedAction();
                resetBins();
                _paused = false;
                snprintf(_status, sizeof(_status), "SCANNING %s", kScanBands[_band].label);
            } else {
                snprintf(_status, sizeof(_status), "SX1262 ERR %d", _drv.lastErr());
            }
        }
        return false;
    }
    if (rectHit(x, y, 112, 126, 90, 40)) {
        _paused = !_paused;
        return false;
    }
    if (rectHit(x, y, 208, 126, 106, 40)) {
        _band = (_band + 1) % 3;
        resetBins();
        if (_drv.isReady()) {
            snprintf(_status, sizeof(_status), "SCANNING %s", kScanBands[_band].label);
        }
        return false;
    }
    if (rectHit(x, y, 320, 126, 74, 40)) {
        resetBins();
        return false;
    }
    return false;
}

bool RfScanApp::handleGenTouch(int x, int y, HardwareManager &hw) {
    // Row 1 (y=126..164): Band presets 315.0 | 433.92 | 868.0 | 915.0
    for (int i = 0; i < 4; ++i) {
        if (rectHit(x, y, 18 + i * 95, 126, 89, 38)) {
            _genFreqMhz = kGenPresets[i];
            applyGenParams(hw);
            return false;
        }
    }

    // Row 2 (y=172..210): -1 | -.1 | FREQ | +.1 | +1
    if (rectHit(x, y, 18, 172, 54, 38)) {
        _genFreqMhz -= 1.0f;
        if (_genFreqMhz < 150.0f) _genFreqMhz = 150.0f;
        applyGenParams(hw);
        return false;
    }
    if (rectHit(x, y, 76, 172, 54, 38)) {
        _genFreqMhz -= 0.1f;
        if (_genFreqMhz < 150.0f) _genFreqMhz = 150.0f;
        applyGenParams(hw);
        return false;
    }
    if (rectHit(x, y, 280, 172, 54, 38)) {
        _genFreqMhz += 0.1f;
        if (_genFreqMhz > 960.0f) _genFreqMhz = 960.0f;
        applyGenParams(hw);
        return false;
    }
    if (rectHit(x, y, 338, 172, 54, 38)) {
        _genFreqMhz += 1.0f;
        if (_genFreqMhz > 960.0f) _genFreqMhz = 960.0f;
        applyGenParams(hw);
        return false;
    }

    // Row 3 (y=220..258): Mode CW | FSK | PULSE | CHIRP
    for (int i = 0; i < 4; ++i) {
        if (rectHit(x, y, 18 + i * 95, 220, 89, 38)) {
            _genMode = static_cast<GenMode>(i);
            applyGenParams(hw);
            return false;
        }
    }

    // Row 4 (y=266..304): TX Power 2 | 10 | 17 | 22 dBm
    for (int i = 0; i < 4; ++i) {
        if (rectHit(x, y, 18 + i * 95, 266, 89, 38)) {
            _txPwrIdx = static_cast<uint8_t>(i);
            applyGenParams(hw);
            return false;
        }
    }

    // Pulse rate toggle inside telemetry card when in PULSE mode (y=366..406)
    if (_genMode == GenMode::PULSE && rectHit(x, y, 244, 368, 134, 36)) {
        _pulseSlow = !_pulseSlow;
        return false;
    }

    // Big Bottom TX ON / STOP TX button (y=424..486)
    if (rectHit(x, y, 18, 424, 374, 62)) {
        if (_genActive) {
            stopGen(hw, true);
        } else {
            startGen(hw);
        }
        return false;
    }
    return false;
}

void RfScanApp::render(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);

    // Mode Tabs: SCAN | GEN (y=84..118)
    bool isScan = (_tab == Tab::SCAN);
    c.fillChamferRect(18, 84, 182, 34, 8, isScan ? cPrimary : cSurface);
    c.drawChamferRect(18, 84, 182, 34, 8, 2, isScan ? cPrimary : cBorder);
    c.drawTextCentered(109, 94, "SCAN", 2, isScan ? 0x0000 : cMid, 1);

    c.fillChamferRect(210, 84, 182, 34, 8, !isScan ? cPrimary : cSurface);
    c.drawChamferRect(210, 84, 182, 34, 8, 2, !isScan ? cPrimary : cBorder);
    c.drawTextCentered(301, 94, "GEN", 2, !isScan ? 0x0000 : cMid, 1);

    if (isScan) {
        renderScan(c, theme);
    } else {
        renderGen(c, theme);
    }
}

void RfScanApp::renderScan(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);
    const uint16_t cGrid    = Canvas::rgbScaled(theme.primary, 40);

    const bool on = _drv.isReady();

    // Controls row (y=126..166)
    c.fillChamferRect(16, 126, 90, 40, 8, on ? cPrimary : cSurface);
    c.drawChamferRect(16, 126, 90, 40, 8, 2, cPrimary);
    c.drawTextCentered(61, 139, on ? "ON" : "OFF", 2, on ? 0x0000 : cPrimary, 1);

    c.fillChamferRect(112, 126, 90, 40, 8, _paused ? Canvas::rgbScaled(theme.primary, 38) : cSurface);
    c.drawChamferRect(112, 126, 90, 40, 8, 1, cBorder);
    c.drawTextCentered(157, 139, _paused ? "PLAY" : "HOLD", 2, cPrimary, 1);

    c.fillChamferRect(208, 126, 106, 40, 8, cSurface);
    c.drawChamferRect(208, 126, 106, 40, 8, 1, cBorder);
    c.drawTextCentered(261, 139, kScanBands[_band].label, 2, cPrimary, 1);

    c.fillChamferRect(320, 126, 74, 40, 8, cSurface);
    c.drawChamferRect(320, 126, 74, 40, 8, 1, cBorder);
    c.drawTextCentered(357, 139, "CLR", 2, cMid, 1);

    // Spectrum Graph Container (y=176..406)
    const int gx = 18, gy = 176, gw = 374, gh = 230;
    c.fillChamferRect(gx, gy, gw, gh, 10, cSurface);
    c.drawChamferRect(gx, gy, gw, gh, 10, 2, cBorder);

    // Reference dBm horizontal lines (-40, -60, -80, -100, -120)
    const int plotX = gx + 36;
    const int plotY = gy + 16;
    const int plotW = gw - 46;
    const int plotH = gh - 42;

    for (int i = 0; i <= 4; ++i) {
        int ly = plotY + (plotH * i) / 4;
        c.drawHLine(plotX, ly, plotW, cGrid);
        char lbl[8];
        snprintf(lbl, sizeof(lbl), "%d", -40 - i * 20);
        c.drawText(gx + 5, ly - 3, lbl, 1, cDim, 1);
    }

    // 32 live RSSI bars + peak markers
    const float barPitch = static_cast<float>(plotW) / BIN_COUNT;
    const int barW = static_cast<int>(barPitch) - 2;

    for (int i = 0; i < BIN_COUNT; ++i) {
        int bx = plotX + static_cast<int>(i * barPitch) + 1;
        float normCur = (_curRssi[i] + 125.0f) / 95.0f;
        if (normCur < 0.0f) normCur = 0.0f;
        if (normCur > 1.0f) normCur = 1.0f;
        int bh = static_cast<int>(normCur * plotH);
        if (bh < 2) bh = 2;

        uint16_t barCol = (i == _curBin && on && !_paused) ? cPrimary : cMid;
        c.fillRect(bx, plotY + plotH - bh, barW > 1 ? barW : 2, bh, barCol);

        float normPk = (_peakRssi[i] + 125.0f) / 95.0f;
        if (normPk < 0.0f) normPk = 0.0f;
        if (normPk > 1.0f) normPk = 1.0f;
        int py = plotY + plotH - static_cast<int>(normPk * plotH);
        c.fillRect(bx, py - 2, barW > 1 ? barW : 2, 2, cPrimary);
    }

    // Frequency axis labels
    char fStart[12], fMid[12], fEnd[12];
    snprintf(fStart, sizeof(fStart), "%.1f", binFreq(0));
    snprintf(fMid, sizeof(fMid), "%.1f", binFreq(BIN_COUNT / 2));
    snprintf(fEnd, sizeof(fEnd), "%.1f", binFreq(BIN_COUNT - 1));
    c.drawText(plotX, gy + gh - 18, fStart, 1, cDim, 1);
    c.drawTextCentered(plotX + plotW / 2, gy + gh - 18, fMid, 1, cDim, 1);
    c.drawTextRight(plotX + plotW, gy + gh - 18, fEnd, 1, cDim, 1);

    // Bottom Telemetry Card (y=414..486)
    c.fillChamferRect(18, 414, 374, 72, 10, cSurface);
    c.drawChamferRect(18, 414, 374, 72, 10, 2, cBorder);

    char peakStr[36], floorStr[36];
    snprintf(peakStr, sizeof(peakStr), "PEAK: %.2f MHZ  %.0f DBM", _globalPeakFreq, _globalPeakDbm);
    snprintf(floorStr, sizeof(floorStr), "FLOOR: %.0f DBM   %s", _floorDbm, on ? (_paused ? "PAUSED" : "LIVE") : "OFF");
    c.drawText(30, 428, peakStr, 2, cPrimary, 1);
    c.drawText(30, 456, floorStr, 2, cMid, 1);
}

void RfScanApp::renderGen(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 170);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 95);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 120);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);
    const uint16_t cActive  = Canvas::rgbScaled(theme.primary, 38);

    // Row 1 (y=126..164): Band presets 315.0 | 433.92 | 868.0 | 915.0
    for (int i = 0; i < 4; ++i) {
        int bx = 18 + i * 95;
        bool sel = fabsf(_genFreqMhz - kGenPresets[i]) < 0.05f;
        c.fillChamferRect(bx, 126, 89, 38, 7, sel ? cActive : cSurface);
        c.drawChamferRect(bx, 126, 89, 38, 7, sel ? 2 : 1, sel ? cPrimary : cBorder);
        c.drawTextCentered(bx + 44, 138, kGenPresetLabels[i], 2, sel ? cPrimary : cMid, 1);
    }

    // Row 2 (y=172..210): -1 | -.1 | FREQ | +.1 | +1
    c.fillChamferRect(18, 172, 54, 38, 7, cSurface);
    c.drawChamferRect(18, 172, 54, 38, 7, 1, cBorder);
    c.drawTextCentered(45, 184, "-1", 2, cPrimary, 1);

    c.fillChamferRect(76, 172, 54, 38, 7, cSurface);
    c.drawChamferRect(76, 172, 54, 38, 7, 1, cBorder);
    c.drawTextCentered(103, 184, "-.1", 2, cPrimary, 1);

    char freqBuf[18];
    snprintf(freqBuf, sizeof(freqBuf), "%.2fM", _genFreqMhz);
    c.drawTextCentered(205, 184, freqBuf, 2, cPrimary, 1);

    c.fillChamferRect(280, 172, 54, 38, 7, cSurface);
    c.drawChamferRect(280, 172, 54, 38, 7, 1, cBorder);
    c.drawTextCentered(307, 184, "+.1", 2, cPrimary, 1);

    c.fillChamferRect(338, 172, 54, 38, 7, cSurface);
    c.drawChamferRect(338, 172, 54, 38, 7, 1, cBorder);
    c.drawTextCentered(365, 184, "+1", 2, cPrimary, 1);

    // Row 3 (y=220..258): Signal Mode CW | FSK | PULSE | CHIRP
    for (int i = 0; i < 4; ++i) {
        int bx = 18 + i * 95;
        bool sel = (static_cast<int>(_genMode) == i);
        c.fillChamferRect(bx, 220, 89, 38, 7, sel ? cActive : cSurface);
        c.drawChamferRect(bx, 220, 89, 38, 7, sel ? 2 : 1, sel ? cPrimary : cBorder);
        c.drawTextCentered(bx + 44, 232, kGenModeLabels[i], 2, sel ? cPrimary : cMid, 1);
    }

    // Row 4 (y=266..304): TX Power 2 | 10 | 17 | 22 dBm
    for (int i = 0; i < 4; ++i) {
        int bx = 18 + i * 95;
        bool sel = (_txPwrIdx == i);
        char pLbl[12];
        snprintf(pLbl, sizeof(pLbl), "%dDBM", kTxPowers[i]);
        c.fillChamferRect(bx, 266, 89, 38, 7, sel ? cActive : cSurface);
        c.drawChamferRect(bx, 266, 89, 38, 7, sel ? 2 : 1, sel ? cPrimary : cBorder);
        c.drawTextCentered(bx + 44, 278, pLbl, 2, sel ? cPrimary : cMid, 1);
    }

    // Status Telemetry Card (y=316..414)
    c.fillChamferRect(18, 316, 374, 98, 10, cSurface);
    c.drawChamferRect(18, 316, 374, 98, 10, 2, _genActive ? cPrimary : cBorder);

    const char *modeDesc = "CW UNMODULATED CARRIER";
    if (_genMode == GenMode::FSK)   modeDesc = "GFSK MODULATED BURST";
    if (_genMode == GenMode::PULSE) modeDesc = "OOK PULSED RF CARRIER";
    if (_genMode == GenMode::CHIRP) modeDesc = "LORA CHIRP BEACON";

    c.drawText(30, 328, modeDesc, 2, cPrimary, 1);
    c.drawHLine(30, 352, 350, Canvas::rgbScaled(theme.primary, 48));

    if (_genActive) {
        uint32_t sec = (millis() - _genStartMs) / 1000UL;
        char liveBuf[40];
        if (_genMode == GenMode::CW) {
            snprintf(liveBuf, sizeof(liveBuf), "TX ACTIVE  %lus", static_cast<unsigned long>(sec));
        } else {
            snprintf(liveBuf, sizeof(liveBuf), "TX #%lu  %lus",
                     static_cast<unsigned long>(_genBurstCount), static_cast<unsigned long>(sec));
        }
        c.drawText(30, 368, liveBuf, 2, cPrimary, 1);
    } else {
        char stBuf[40];
        snprintf(stBuf, sizeof(stBuf), "STANDBY  %.2fMHZ +%dDBM", _genFreqMhz, kTxPowers[_txPwrIdx]);
        c.drawText(30, 368, stBuf, 2, cMid, 1);
    }

    if (_genMode == GenMode::PULSE) {
        c.fillChamferRect(244, 364, 134, 36, 7, cActive);
        c.drawChamferRect(244, 364, 134, 36, 7, 1, cPrimary);
        c.drawTextCentered(311, 375, _pulseSlow ? "RATE:500MS" : "RATE:200MS", 1, cPrimary, 1);
    }

    // Big Bottom Control: TX ON / STOP TX (y=424..486)
    c.fillChamferRect(18, 424, 374, 62, 12, _genActive ? cPrimary : cActive);
    c.drawChamferRect(18, 424, 374, 62, 12, 2, cPrimary);
    c.drawTextCentered(205, 446, _genActive ? "STOP TX" : "TX ON", 3, _genActive ? 0x0000 : cPrimary, 1);
}
