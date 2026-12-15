#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <RadioLib.h>
#include <SPI.h>
#include <stdio.h>
#include <string.h>

#include "hw/BoardConfig.h"
#include "hw/HardwareManager.h"
#include "app/ThemeManager.h"
#include "app/BootAnimation.h"
#include "app/WatchUI.h"

static HardwareManager g_hw;
static ThemeManager g_themes;
static WatchUI g_ui(g_hw, g_themes);

namespace {

static char s_cmdBuf[96];
static int s_cmdLen = 0;

static void runSerialWifiScan() {
    Serial.println("[DIAG] WIFISCAN: starting ESP32-S3 STA scan (CH 1-13)...");
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, false);

    wifi_country_t cc = {};
    cc.cc[0] = '0'; cc.cc[1] = '1'; cc.cc[2] = ' ';
    cc.schan = 1; cc.nchan = 13; cc.max_tx_power = 20;
    cc.policy = WIFI_COUNTRY_POLICY_MANUAL;
    esp_wifi_set_country(&cc);

    delay(200);
    WiFi.scanDelete();

    int r = WiFi.scanNetworks(true, false, false, 300);
    Serial.printf("[DIAG] WIFISCAN: scanNetworks(async) returned %d\n", r);
    int n = r;
    if (r == WIFI_SCAN_RUNNING) {
        uint32_t t0 = millis();
        while ((n = WiFi.scanComplete()) == WIFI_SCAN_RUNNING && (millis() - t0 < 10000)) {
            delay(100);
        }
    }

    Serial.printf("[DIAG] WIFISCAN: RESULT count=%d\n", n);
    if (n > 0) {
        int show = (n > 15) ? 15 : n;
        for (int i = 0; i < show; ++i) {
            Serial.printf("  [%02d] SSID=\"%s\" RSSI=%d dBm CH=%d AUTH=%d\n",
                          i + 1, WiFi.SSID(i).c_str(), WiFi.RSSI(i),
                          WiFi.channel(i), static_cast<int>(WiFi.encryptionType(i)));
        }
    }
    WiFi.scanDelete();
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_OFF);
    Serial.println("[DIAG] WIFISCAN: done -> WIFI_OFF");
}

static void runSerialLoraTest() {
    Serial.println("[DIAG] LORATEST: testing SX1262 LoRa TX + RX + CW + FSK...");
    if (!g_hw.setLoraPower(true)) {
        Serial.println("[DIAG] LORATEST: power rail FAIL");
        return;
    }
    Module mod(BoardConfig::PIN_LORA_CS, BoardConfig::PIN_LORA_IRQ,
               BoardConfig::PIN_LORA_RST, BoardConfig::PIN_LORA_BUSY, SPI);
    SX1262 radio(&mod);

    int st = radio.begin(433.0f, 125.0f, 9, 7, 0x12, 10, 8, 1.8f, false);
    if (st == RADIOLIB_ERR_NONE) {
        radio.setDio2AsRfSwitch(true);
        int stTx = radio.transmit("CGB-TEST");
        int stRx = radio.startReceive();
        radio.standby();
        int stCw = radio.transmitDirect(0);
        delay(20);
        radio.standby();
        int stFsk = radio.beginFSK(433.92f, 4.8f, 25.0f, 156.2f, 10, 16, 1.8f, false);
        int stFskTx = -1;
        if (stFsk == RADIOLIB_ERR_NONE) {
            radio.setDio2AsRfSwitch(true);
            uint8_t frame[8] = {0xC6, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x01};
            stFskTx = radio.transmit(frame, sizeof(frame));
        }
        radio.standby();
        radio.sleep(false);
        Serial.printf("[DIAG] LORATEST: LoRa=%d TX=%d RX=%d CW=%d FSK=%d FSK_TX=%d\n",
                      st, stTx, stRx, stCw, stFsk, stFskTx);
    } else {
        Serial.printf("[DIAG] LORATEST: begin FAIL (%d)\n", st);
    }
    g_hw.setLoraPower(false);
}

static void handleSerialCommand(const char *cmd) {
    if (strncmp(cmd, "SETTIME ", 8) == 0) {
        int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
        if (sscanf(cmd + 8, "%d %d %d %d %d %d", &y, &mo, &d, &h, &mi, &s) == 6 &&
            y >= 2024 && y <= 2099 && mo >= 1 && mo <= 12 && d >= 1 && d <= 31 &&
            h >= 0 && h <= 23 && mi >= 0 && mi <= 59 && s >= 0 && s <= 59) {
            WatchTime wt;
            wt.year    = static_cast<uint16_t>(y);
            wt.month   = static_cast<uint8_t>(mo);
            wt.day     = static_cast<uint8_t>(d);
            wt.hour    = static_cast<uint8_t>(h);
            wt.minute  = static_cast<uint8_t>(mi);
            wt.second  = static_cast<uint8_t>(s);
            wt.weekday = HardwareManager::calcWeekday(wt.year, wt.month, wt.day);
            g_hw.setTime(wt);
            g_ui.forceRedraw();
            WatchTime rb = g_hw.getTime();
            Serial.printf("[RTC] SET OK -> %04u-%02u-%02u %02u:%02u:%02u (WKD=%u)\n",
                          rb.year, rb.month, rb.day, rb.hour, rb.minute, rb.second, rb.weekday);
        } else {
            Serial.println("[RTC] ERR: Usage SETTIME YYYY MM DD HH MM SS");
        }
    } else if (strcmp(cmd, "GETTIME") == 0) {
        WatchTime rb = g_hw.getTime();
        Serial.printf("[RTC] NOW -> %04u-%02u-%02u %02u:%02u:%02u (WKD=%u)\n",
                      rb.year, rb.month, rb.day, rb.hour, rb.minute, rb.second, rb.weekday);
    } else if (strcmp(cmd, "WIFISCAN") == 0) {
        runSerialWifiScan();
    } else if (strcmp(cmd, "LORATEST") == 0) {
        runSerialLoraTest();
    } else if (strcmp(cmd, "NOTESTEST") == 0) {
        g_ui.notesApp().runSelfTest(g_hw);
    } else if (strcmp(cmd, "CHATTEST") == 0) {
        g_ui.chatApp().runSelfTest();
    } else if (strcmp(cmd, "ESPTEST") == 0) {
        g_ui.espApp().runSelfTest(g_hw, g_themes);
    } else if (strcmp(cmd, "WEBTEST") == 0) {
        g_ui.wifiApp().runWebSelfTest();
    } else if (strcmp(cmd, "AITEST") == 0) {
        g_ui.aiApp().runSelfTest();
    } else if (strcmp(cmd, "AIBLE") == 0) {
        // Start BLE advertise without opening AI UI (for SLEEP/WAKE resume checks).
        Serial.println("[DIAG] AIBLE: starting BLE thin-client advertise");
        g_ui.aiApp().onEnter(g_hw);
        Serial.printf("[DIAG] AIBLE: ready=%d connected=%d\n",
                      g_ui.aiApp().bleRunning() ? 1 : 0,
                      g_ui.aiApp().bleConnected() ? 1 : 0);
    } else if (strcmp(cmd, "SLEEP") == 0) {
        // Same path as bottom-button / auto-timeout sleep → enterIdlePower radios off.
        Serial.println("[DIAG] SLEEP: forcing display sleep (radios should soft-stop)");
        if (!g_hw.isScreenAsleep()) {
            g_hw.sleepScreen();
        } else {
            Serial.println("[DIAG] SLEEP: already asleep");
        }
    } else if (strcmp(cmd, "WAKE") == 0) {
        Serial.println("[DIAG] WAKE: forcing display wake (BLE should re-advertise if needed)");
        if (g_hw.isScreenAsleep()) {
            g_hw.wakeScreen(g_themes.brightness());
        } else {
            Serial.println("[DIAG] WAKE: already awake");
        }
        Serial.printf("[DIAG] WAKE: AI bleReady=%d connected=%d wantResume=%d\n",
                      g_ui.aiApp().bleRunning() ? 1 : 0,
                      g_ui.aiApp().bleConnected() ? 1 : 0,
                      g_ui.aiApp().wantsBleAfterWake() ? 1 : 0);
    } else if (cmd[0] != '\0') {
        Serial.printf("[CMD] Unknown: %s (cmds: SETTIME, GETTIME, WIFISCAN, LORATEST, NOTESTEST, CHATTEST, ESPTEST, WEBTEST, AITEST, AIBLE, SLEEP, WAKE)\n", cmd);
    }
}

static void pollSerialCommands() {
    while (Serial.available() > 0) {
        int ch = Serial.read();
        if (ch < 0) break;
        if (ch == '\r' || ch == '\n') {
            if (s_cmdLen > 0) {
                s_cmdBuf[s_cmdLen] = '\0';
                handleSerialCommand(s_cmdBuf);
                s_cmdLen = 0;
            }
        } else if (s_cmdLen < static_cast<int>(sizeof(s_cmdBuf)) - 1) {
            s_cmdBuf[s_cmdLen++] = static_cast<char>(ch);
        }
    }
}

} // namespace

void setup() {
    Serial.begin(115200);
    delay(250);
    Serial.println("\n==========================================");
    Serial.println("  CGB OS // LilyGO T-Watch Ultra (ESP32-S3)");
    Serial.println("==========================================");

    g_themes.begin();
    Serial.printf("[CFG] Theme=%s Brightness=%u Sleep=%us Haptics=%s TZ=UTC%+d\n",
                  g_themes.current().name,
                  g_themes.brightness(),
                  g_themes.sleepTimeoutSec(),
                  g_themes.hapticsEnabled() ? "ON" : "OFF",
                  g_themes.utcOffsetHours());

    if (!g_hw.begin()) {
        Serial.println("[ERR] Display initialization failed!");
    }

    // One-shot hardware probe (Wi-Fi, BHI260AP, SX1262, GPS) — powers all radios OFF after probe
    g_hw.probeOptionalPeripherals();

    // Play smooth flash-reveal CGB splash animation on boot/reboot
    BootAnimation::play(g_hw, g_themes);

    // Enter interactive CGB watchface & menu UI
    g_ui.begin();
    Serial.println("[SYS] Ready.");
}

void loop() {
    pollSerialCommands();
    g_ui.update();
    // Longer yield while the AMOLED is off — avoid busy-spinning the CPU overnight.
    delay(g_hw.isScreenAsleep() ? 40 : 5);
}
