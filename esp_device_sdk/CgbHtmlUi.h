#pragma once

/*
 * Lightweight SoftAP + CGB HTML control helper for DIY ESP devices.
 * Watch: LilyGO T-Watch Ultra → WI-FI app → join SoftAP (SSID CGB-*) →
 * auto GET http://192.168.4.1/ and render compact CGB HTML widgets.
 *
 * Arduino-ESP32 2.x / 3.x (ESP32 / S3 / C3). No ESP-NOW required.
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>

class CgbHtmlUi {
public:
    bool begin(const char *ssid, const char *pass = nullptr, uint8_t channel = 1) {
        if (!ssid || !*ssid) return false;
        strncpy(_ssid, ssid, sizeof(_ssid) - 1);
        _ssid[sizeof(_ssid) - 1] = '\0';

        WiFi.persistent(false);
        WiFi.mode(WIFI_AP);
        IPAddress ip(192, 168, 4, 1);
        IPAddress gw(192, 168, 4, 1);
        IPAddress mask(255, 255, 255, 0);
        WiFi.softAPConfig(ip, gw, mask);

        bool ok = false;
        if (pass && strlen(pass) >= 8) {
            ok = WiFi.softAP(_ssid, pass, channel, 0, 4);
        } else {
            ok = WiFi.softAP(_ssid, nullptr, channel, 0, 4);
        }
        if (!ok) return false;

        _dns.start(53, "*", ip);

        _web.on("/", HTTP_GET, [this]() { sendPage(); });
        _web.on("/index.html", HTTP_GET, [this]() { sendPage(); });
        _web.onNotFound([this]() {
            _web.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
            _web.send(302, "text/plain", "");
        });
        _web.begin();
        _active = true;
        return true;
    }

    void setPage(const char *html) { _pageHtml = html; }

    template <typename Fn>
    void on(const char *path, HTTPMethod method, Fn fn) {
        _web.on(path, method, fn);
    }

    template <typename Fn>
    void onAny(const char *path, Fn fn) {
        _web.on(path, HTTP_GET, fn);
        _web.on(path, HTTP_POST, fn);
    }

    WebServer &server() { return _web; }

    void loop() {
        if (!_active) return;
        _dns.processNextRequest();
        _web.handleClient();
    }

    void end() {
        if (!_active) return;
        _web.stop();
        _dns.stop();
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_OFF);
        _active = false;
    }

    bool active() const { return _active; }
    const char *ssid() const { return _ssid; }

    int argInt(const char *name, int fallback = 0) {
        if (!_web.hasArg(name)) return fallback;
        return _web.arg(name).toInt();
    }

    void sendJson(int code, const String &json) {
        _web.send(code, "application/json", json);
    }

    void sendOkState(uint8_t id, int value, const char *text = nullptr) {
        String j = "{\"id\":";
        j += id;
        j += ",\"value\":";
        j += value;
        if (text) {
            j += ",\"text\":\"";
            j += text;
            j += "\"";
        }
        j += "}";
        sendJson(200, j);
    }

private:
    void sendPage() {
        if (_pageHtml) {
            _web.send(200, "text/html; charset=utf-8", _pageHtml);
        } else {
            _web.send(200, "text/html", F("<html><body>CGB</body></html>"));
        }
    }

    WebServer _web{80};
    DNSServer _dns;
    const char *_pageHtml = nullptr;
    char _ssid[24] = {};
    bool _active = false;
};
