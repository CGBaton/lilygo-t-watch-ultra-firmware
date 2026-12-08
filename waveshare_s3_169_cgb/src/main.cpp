#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <string.h>

#include "hw/HardwareManager.h"
#include "app/ThemeManager.h"
#include "app/BootAnimation.h"
#include "app/WatchUI.h"

static HardwareManager g_hw;
static ThemeManager    g_themes;
static WatchUI         g_ui(g_hw, g_themes);

static char g_serialBuf[96];
static int  g_serialLen = 0;

static void pollSerialCommands() {
    while (Serial.available() > 0) {
        char c = static_cast<char>(Serial.read());
        if (c == '\r') continue;
        if (c == '\n') {
            if (g_serialLen > 0) {
                g_serialBuf[g_serialLen] = '\0';
                g_ui.handleSerialCommand(g_serialBuf);
                g_serialLen = 0;
            }
        } else if (g_serialLen < static_cast<int>(sizeof(g_serialBuf)) - 1) {
            g_serialBuf[g_serialLen++] = c;
        }
    }
}

void setup() {
    Serial.begin(115200);
    // Brief wait for USB CDC enumeration without stalling battery-only cold boot
    const uint32_t t0 = millis();
    while (!Serial && (millis() - t0 < 600)) {
        delay(10);
    }

    // Keep Wi-Fi completely OFF at boot (radio activates only inside CHAT / WI-FI / NOTES AP)
    WiFi.mode(WIFI_OFF);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    Serial.println("\n=== CGB MINI OS — Waveshare ESP32-S3-Touch-LCD-1.69 ===");
    Serial.printf("[SYS] Chip=%s Rev=%d Flash=%uMB PSRAM=%uKB MAC=%02X:%02X:%02X:%02X:%02X:%02X\n",
                  ESP.getChipModel(), ESP.getChipRevision(),
                  static_cast<unsigned>(ESP.getFlashChipSize() / (1024 * 1024)),
                  static_cast<unsigned>(ESP.getPsramSize() / 1024),
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    if (!LittleFS.begin(true)) {
        Serial.println("[FS] LittleFS mount FAILED!");
    } else {
        Serial.printf("[FS] LittleFS OK total=%uKB used=%uKB\n",
                      static_cast<unsigned>(LittleFS.totalBytes() / 1024),
                      static_cast<unsigned>(LittleFS.usedBytes() / 1024));
    }

    g_themes.begin();

    if (!g_hw.begin()) {
        Serial.println("[SYS] Hardware init failed!");
        return;
    }

    BootAnimation::play(g_hw, g_themes);
    g_ui.begin();
    Serial.println("[SYS] READY");
}

void loop() {
    pollSerialCommands();
    g_ui.update();
    delay(4);
}
