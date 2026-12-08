#pragma once

#include <stdint.h>

// Waveshare ESP32-S3-Touch-LCD-1.69 (V2.1 / ESP32-S3R8 16MB Flash + 8MB OPI PSRAM)
namespace BoardConfig {

// Display: 1.69" IPS TFT 240x280 ST7789V2 (rounded corners, 20px vertical RAM offset)
static constexpr uint16_t SCREEN_WIDTH     = 240;
static constexpr uint16_t SCREEN_HEIGHT    = 280;
static constexpr uint16_t PANEL_COL_OFFSET = 0;
static constexpr uint16_t PANEL_ROW_OFFSET = 20;
static constexpr uint32_t DISP_SPI_MHZ     = 60;

// 4-wire SPI LCD pins
static constexpr int PIN_LCD_DC   = 4;
static constexpr int PIN_LCD_CS   = 5;
static constexpr int PIN_LCD_SCK  = 6;
static constexpr int PIN_LCD_MOSI = 7;
static constexpr int PIN_LCD_RST  = 8;
static constexpr int PIN_LCD_BL   = 15;

// Shared I2C bus (CST816T Touch + PCF85063ATL RTC + QMI8658C IMU)
static constexpr int PIN_I2C_SCL  = 10;
static constexpr int PIN_I2C_SDA  = 11;
static constexpr uint32_t I2C_HZ  = 400000;

// I2C 7-bit device addresses
static constexpr uint8_t I2C_ADDR_TOUCH = 0x15; // CST816T / CST816D
static constexpr uint8_t I2C_ADDR_RTC   = 0x51; // PCF85063ATL
static constexpr uint8_t I2C_ADDR_IMU   = 0x6B; // QMI8658C (alternate 0x6A)

// Touch control pins
static constexpr int PIN_TP_RST   = 13;
static constexpr int PIN_TP_INT   = 14;

// RTC / IMU interrupt pins (V2.1)
static constexpr int PIN_IMU_INT  = 38;
static constexpr int PIN_RTC_INT  = 39;

// Power control & buttons (V2.1 - GPIO35/36/37 are reserved for 8MB OPI PSRAM)
static constexpr int PIN_BOOT_BTN = 0;  // Active LOW
static constexpr int PIN_SYS_OUT  = 40; // PWR / Key2 button sense (active LOW)
static constexpr int PIN_SYS_EN   = 41; // Battery power hold latch (HIGH = stay ON)

// Battery voltage divider ADC: R3=200k, R7=100k -> VBAT = VADC * 3
static constexpr int PIN_BAT_ADC  = 1;
static constexpr float BAT_ADC_MULT = 3.0f;

// Onboard buzzer (V2.1) - strictly silent on UI interactions; optional timer finish alert
static constexpr int PIN_BUZZER   = 42;

} // namespace BoardConfig
