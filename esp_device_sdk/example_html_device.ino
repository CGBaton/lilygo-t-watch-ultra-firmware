/*
 * CGB Watch — HTML SoftAP Device Example (no ESP-NOW)
 *
 * SoftAP SSID: CGB-LEDTEST (open)
 * Serves a tiny CGB HTML control page at http://192.168.4.1/
 *
 * LED behavior:
 *   - Blinks while NO STA is associated (waiting for phone/watch)
 *   - Solid OFF idle once a STA joins (phone or watch)
 *   - Toggle via HTML /api/led from the watch
 *
 * On LilyGO T-Watch Ultra:
 *   1) Open WI-FI app → WIFI:ON → SCAN
 *   2) Tap CGB-LEDTEST (listed with HTML hint)
 *   3) Watch joins SoftAP, fetches HTML, shows circle LED toggle
 *
 * Works on ESP32 / ESP32-S3 / ESP32-C3 (Arduino IDE & PlatformIO).
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>

// ESP32-C3 SuperMini: blue LED = GPIO8 active-LOW.
// Classic ESP32 DevKit: usually GPIO2 active-HIGH.
#if defined(CONFIG_IDF_TARGET_ESP32C3) || defined(ARDUINO_ESP32C3_DEV)
  #ifndef LED_PIN
    #define LED_PIN 8
  #endif
  #ifndef LED_ACTIVE_LOW
    #define LED_ACTIVE_LOW 1
  #endif
#else
  #ifndef LED_BUILTIN
    #define LED_BUILTIN 2
  #endif
  #ifndef LED_PIN
    #define LED_PIN LED_BUILTIN
  #endif
  #ifndef LED_ACTIVE_LOW
    #define LED_ACTIVE_LOW 0
  #endif
#endif

static constexpr const char *kApSsid = "CGB-LEDTEST";

WebServer server(80);
static bool g_ledOn = false;
static int  g_lastSta = -1;
static uint32_t g_blinkMs = 0;
static bool g_blinkPhase = false;

static void writeLedRaw(bool on) {
#if LED_ACTIVE_LOW
    digitalWrite(LED_PIN, on ? LOW : HIGH);
#else
    digitalWrite(LED_PIN, on ? HIGH : LOW);
#endif
}

static void applyLed() {
    writeLedRaw(g_ledOn);
}

// Compact CGB HTML dialect (watch is NOT a full browser)
static const char kPage[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html>
<head>
  <meta charset="utf-8">
  <meta name="cgb-control" content="1">
  <title>LED TEST</title>
</head>
<body>
  <!-- cgb-ui -->
  <h1>LED TEST</h1>
  <form method="POST" action="/api/led">
    <input type="checkbox" data-id="1" data-label="LED"
           data-action="/api/led" data-color="#001F" class="circle">
    <div class="value" data-id="2" data-label="STATUS">OFF</div>
    <button data-id="3" data-action="/api/ping" class="half">PING</button>
    <button data-id="4" data-action="/api/ping" class="half accent">OK</button>
    <input type="range" data-id="5" data-label="BRT" min="0" max="100" step="5" value="40"
           data-action="/api/bri">
    <button data-id="6" data-action="/api/e1">EXTRA1</button>
    <button data-id="7" data-action="/api/e2">EXTRA2</button>
    <button data-id="8" data-action="/api/e3">EXTRA3</button>
  </form>
</body>
</html>
)HTML";

static void handleRoot() {
    server.send_P(200, "text/html", kPage);
}

static void handleLed() {
    if (server.hasArg("value")) {
        g_ledOn = (server.arg("value").toInt() != 0);
    } else {
        g_ledOn = !g_ledOn;
    }
    applyLed();
    String j = "{\"id\":1,\"value\":";
    j += g_ledOn ? 1 : 0;
    j += ",\"text\":\"";
    j += g_ledOn ? "ON" : "OFF";
    j += "\"}";
    server.send(200, "application/json", j);
    Serial.printf("[LED] %s (sta=%u)\n", g_ledOn ? "ON" : "OFF", WiFi.softAPgetStationNum());
}

static void handlePing() {
    server.send(200, "application/json", "{\"ok\":1}");
    Serial.printf("[PING] sta=%u\n", WiFi.softAPgetStationNum());
}

static void handleBri() {
    int v = server.hasArg("value") ? server.arg("value").toInt() : 0;
    String j = "{\"id\":5,\"value\":";
    j += v;
    j += "}";
    server.send(200, "application/json", j);
    Serial.printf("[BRI] %d\n", v);
}

void setup() {
    Serial.begin(115200);
    delay(200);
    pinMode(LED_PIN, OUTPUT);
    g_ledOn = false;
    applyLed();

    WiFi.persistent(false);
    WiFi.mode(WIFI_AP);
    IPAddress ip(192, 168, 4, 1);
    WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0));
    // Open SoftAP (no password). Channel 1. Max 4 STA.
    bool ok = WiFi.softAP(kApSsid, nullptr, 1, 0, 4);
    Serial.printf("[AP] %s SoftAP=%s IP=%s ch=1\n",
                  kApSsid, ok ? "OK" : "FAIL", WiFi.softAPIP().toString().c_str());
    Serial.println("[AP] LED blinks until a STA joins (phone or watch)");

    server.on("/", HTTP_GET, handleRoot);
    server.on("/index.html", HTTP_GET, handleRoot);
    server.on("/api/led", HTTP_GET, handleLed);
    server.on("/api/led", HTTP_POST, handleLed);
    server.on("/api/ping", HTTP_GET, handlePing);
    server.on("/api/ping", HTTP_POST, handlePing);
    server.on("/api/bri", HTTP_GET, handleBri);
    server.on("/api/bri", HTTP_POST, handleBri);
    server.on("/api/e1", HTTP_POST, handlePing);
    server.on("/api/e2", HTTP_POST, handlePing);
    server.on("/api/e3", HTTP_POST, handlePing);
    server.begin();
}

void loop() {
    server.handleClient();

    int sta = WiFi.softAPgetStationNum();
    if (sta != g_lastSta) {
        g_lastSta = sta;
        Serial.printf("[AP] STA count=%d\n", sta);
        if (sta > 0 && !g_ledOn) {
            // Stop blink visual: leave LED off until HTML toggle
            writeLedRaw(false);
        }
    }

    if (sta == 0) {
        uint32_t now = millis();
        if (now - g_blinkMs >= 350) {
            g_blinkMs = now;
            g_blinkPhase = !g_blinkPhase;
            writeLedRaw(g_blinkPhase);
        }
    } else if (g_ledOn) {
        applyLed();
    }
}
