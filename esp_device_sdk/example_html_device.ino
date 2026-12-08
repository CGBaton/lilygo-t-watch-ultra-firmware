/*
 * CGB Watch — HTML SoftAP Device Example (no ESP-NOW)
 *
 * SoftAP SSID: CGB-LEDTEST (open)
 * Serves a tiny CGB HTML control page at http://192.168.4.1/
 *
 * On LilyGO T-Watch Ultra:
 *   1) Open WI-FI app → WIFI:ON → SCAN
 *   2) Tap CGB-LEDTEST (listed with HTML hint)
 *   3) Watch joins SoftAP, fetches HTML, shows circle LED toggle
 *
 * Optional: copy CgbHtmlUi.h next to this sketch, or paste SoftAP code inline.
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

static void applyLed() {
#if LED_ACTIVE_LOW
    digitalWrite(LED_PIN, g_ledOn ? LOW : HIGH);
#else
    digitalWrite(LED_PIN, g_ledOn ? HIGH : LOW);
#endif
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
  </form>
</body>
</html>
)HTML";

static void handleRoot() {
    server.send_P(200, "text/html", kPage);
}

static void handleLed() {
    // Watch POSTs: id=1&value=0|1  (also accepts GET)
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
    // Also update value card id=2 via a second optional field — watch applies first match;
    // returning HTML refresh is also fine. JSON is enough for the toggle.
    server.send(200, "application/json", j);
    Serial.printf("[LED] %s\n", g_ledOn ? "ON" : "OFF");
}

void setup() {
    Serial.begin(115200);
    pinMode(LED_PIN, OUTPUT);
    g_ledOn = false;
    applyLed();

    WiFi.persistent(false);
    WiFi.mode(WIFI_AP);
    IPAddress ip(192, 168, 4, 1);
    WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0));
    // Open SoftAP (no password). For WPA use 8+ char pass; watch tries 12345678 then keyboard.
    bool ok = WiFi.softAP(kApSsid, nullptr, 1, 0, 4);
    Serial.printf("[AP] %s SoftAP=%s IP=%s\n",
                  kApSsid, ok ? "OK" : "FAIL", WiFi.softAPIP().toString().c_str());

    server.on("/", HTTP_GET, handleRoot);
    server.on("/index.html", HTTP_GET, handleRoot);
    server.on("/api/led", HTTP_GET, handleLed);
    server.on("/api/led", HTTP_POST, handleLed);
    server.begin();
}

void loop() {
    server.handleClient();
}
