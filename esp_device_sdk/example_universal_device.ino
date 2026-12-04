/*
 * CGB Watch ESP-LINK — Universal Device Example
 * Works on ESP32 / ESP32-S3 / ESP32-C3 / ESP8266 (Arduino IDE & PlatformIO)
 *
 * Place CgbEspProto.h and CgbEspDevice.h next to this sketch.
 * Open the "ESP" app on your LilyGO T-Watch Ultra to discover and control this board!
 */

#include <Arduino.h>
#include "CgbEspDevice.h"

CgbEspDevice dev;

// Widget IDs (0..15)
enum MyWidgets : uint8_t {
    W_ID_STATUS  = 0,
    W_ID_LED     = 1,
    W_ID_SPEED   = 2,
    W_ID_DPAD    = 3,
    W_ID_PING    = 4,
    W_ID_TORCH   = 5,
    W_ID_CMD_TXT = 6
};

#ifndef LED_BUILTIN
  #define LED_BUILTIN 2
#endif

static bool     g_ledOn     = false;
static int16_t  g_speedPct  = 50;
static uint32_t g_lastTelMs = 0;

static void onWatchEvent(uint8_t id, uint8_t event, int16_t value, const char *text) {
    Serial.printf("[EVT] id=%u ev=%u val=%d txt='%s'\n", id, event, value, text ? text : "");

    switch (id) {
        case W_ID_LED:
            if (event == EV_CHANGE) {
                g_ledOn = (value != 0);
                digitalWrite(LED_BUILTIN, g_ledOn ? HIGH : LOW);
                dev.sendToast(g_ledOn ? "LED ON" : "LED OFF", 1800);
            }
            break;

        case W_ID_SPEED:
            if (event == EV_CHANGE) {
                g_speedPct = value;
                char buf[32];
                snprintf(buf, sizeof(buf), "SPD %d%%", g_speedPct);
                dev.updateText(W_ID_STATUS, buf);
            }
            break;

        case W_ID_DPAD:
            if (event == EV_DPAD) {
                const char *dirName = "STOP";
                if (value == DPAD_UP)         dirName = "FORWARD";
                else if (value == DPAD_DOWN)  dirName = "BACK";
                else if (value == DPAD_LEFT)  dirName = "LEFT";
                else if (value == DPAD_RIGHT) dirName = "RIGHT";
                dev.updateText(W_ID_STATUS, dirName);
            }
            break;

        case W_ID_PING:
            if (event == EV_CLICK) {
                dev.vibrateWatch(47);              // Short crisp click on watch DRV2605
                dev.sendToast("PING OK!", 2500);
                dev.requestWatchInfo();            // Ask watch for battery + RTC time
            }
            break;

        case W_ID_TORCH:
            if (event == EV_CLICK) {
                dev.setWatchTorch(true);           // Turn on watch white flashlight overlay
            }
            break;

        case W_ID_CMD_TXT:
            if (event == EV_TEXT) {
                char msg[64];
                snprintf(msg, sizeof(msg), "RX: %s", text);
                dev.sendToast(msg, 3000);
            }
            break;

        default:
            break;
    }
}

static void onWatchInfo(const CgbEspWatchInfoPkt &info) {
    Serial.printf("[WATCH] BAT=%d%% CHG=%u BRT=%u THEME=%u TIME=%04u-%02u-%02u %02u:%02u:%02u\n",
                  info.batteryPct, info.charging, info.brightness, info.theme,
                  info.year, info.month, info.day, info.hour, info.minute, info.second);
    char buf[32];
    snprintf(buf, sizeof(buf), "W:%d%% %02u:%02u", info.batteryPct, info.hour, info.minute);
    dev.updateText(W_ID_STATUS, buf);
}

static void onWatchConnect(bool connected) {
    Serial.printf("[LINK] Watch %s\n", connected ? "CONNECTED" : "DISCONNECTED");
    if (connected) {
        dev.sendToast("MY ROVER READY", 2200);
    }
}

void setup() {
    Serial.begin(115200);
    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);

    // 1. Define UI widgets (up to 16)
    dev.addValue (W_ID_STATUS,  "STATUS",     "READY");
    dev.addToggle(W_ID_LED,     "LED POWER",  false);
    dev.addSlider(W_ID_SPEED,   "SPEED %",    0, 100, 5, 50);
    dev.addDpad  (W_ID_DPAD,    "DRIVE PAD");
    dev.addButton(W_ID_PING,    "PING WATCH", WFLAG_HALF_WIDTH | WFLAG_ACCENT);
    dev.addButton(W_ID_TORCH,   "TORCH ON",   WFLAG_HALF_WIDTH);
    dev.addInput (W_ID_CMD_TXT, "COMMAND",    "HELLO");

    // 2. Attach callbacks
    dev.onEvent(onWatchEvent);
    dev.onWatchInfo(onWatchInfo);
    dev.onConnect(onWatchConnect);

    // 3. Start ESP-NOW on Channel 1 (autoRequestConnect=true shows [REQ] badge on watch)
    if (!dev.begin("MY ROVER", "4WD ESP32 DEMO", true)) {
        Serial.println("[ERR] ESP-NOW init failed!");
    } else {
        Serial.println("[OK] CGB ESP-LINK device ready on CH 1");
    }
}

void loop() {
    dev.loop();

    // Example live telemetry update every 5 seconds while connected
    if (dev.isConnected() && millis() - g_lastTelMs >= 5000) {
        g_lastTelMs = millis();
        char up[32];
        snprintf(up, sizeof(up), "UP %lus | %d%%", millis() / 1000, g_speedPct);
        dev.updateText(W_ID_STATUS, up);
    }
}
