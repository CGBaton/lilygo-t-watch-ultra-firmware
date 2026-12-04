#pragma once

#include <stdint.h>

namespace BoardConfig {

// Display physical portrait geometry (CO5300 2.06" AMOLED, rotation 0)
static constexpr uint16_t SCREEN_WIDTH      = 410;
static constexpr uint16_t SCREEN_HEIGHT     = 502;
static constexpr uint16_t PANEL_COL_OFFSET  = 22;
static constexpr uint16_t PANEL_ROW_OFFSET  = 0;

// QSPI Display pins (verified from Xinyuan-LilyGO/LilyGoLib)
static constexpr int PIN_DISP_CS            = 41;
static constexpr int PIN_DISP_SCK           = 40;
static constexpr int PIN_DISP_D0            = 38;
static constexpr int PIN_DISP_D1            = 39;
static constexpr int PIN_DISP_D2            = 42;
static constexpr int PIN_DISP_D3            = 45;
static constexpr int PIN_DISP_RST           = 37;
static constexpr int PIN_DISP_TE            = 6;

// Shared I2C Bus
static constexpr int PIN_I2C_SDA            = 3;
static constexpr int PIN_I2C_SCL            = 2;
static constexpr uint32_t I2C_FREQ_HZ       = 400000;

// I2C 7-bit addresses (verified from LilyGoWatchUltra.h)
static constexpr uint8_t I2C_ADDR_TOUCH_PRI = 0x1A;
static constexpr uint8_t I2C_ADDR_TOUCH_ALT = 0x5A;
static constexpr uint8_t I2C_ADDR_XL9555    = 0x20;
static constexpr uint8_t I2C_ADDR_BHI260    = 0x28;
static constexpr uint8_t I2C_ADDR_AXP2101   = 0x34;
static constexpr uint8_t I2C_ADDR_PCF85063  = 0x51;
static constexpr uint8_t I2C_ADDR_DRV2605   = 0x5A;

// Interrupt & button GPIOs
static constexpr int PIN_BOOT_BTN           = 0;
static constexpr int PIN_RTC_INT            = 1;
static constexpr int PIN_PMU_INT            = 7;
static constexpr int PIN_SENSOR_INT         = 8;
static constexpr int PIN_TP_INT             = 12;

// Shared SPI Bus (SPI2_HOST: LoRa SX1262, SD, NFC)
static constexpr int PIN_SPI_MISO           = 33;
static constexpr int PIN_SPI_MOSI           = 34;
static constexpr int PIN_SPI_SCK            = 35;

static constexpr int PIN_NFC_CS             = 4;
static constexpr int PIN_SD_CS              = 21;

// Sub-GHz LoRa Transceiver (SX1262 — powered by AXP2101 ALDO3 = 3.3V)
static constexpr int PIN_LORA_CS            = 36;
static constexpr int PIN_LORA_RST           = 47;
static constexpr int PIN_LORA_BUSY          = 48;
static constexpr int PIN_LORA_IRQ           = 14; // DIO1

// GNSS / GPS Module (U-Blox — powered by AXP2101 BLDO1 = 3.3V)
static constexpr int PIN_GPS_TX             = 43; // ESP32 TX -> GPS RX
static constexpr int PIN_GPS_RX             = 44; // ESP32 RX <- GPS TX
static constexpr int PIN_GPS_PPS            = 13;
static constexpr uint32_t GPS_BAUD          = 38400;

// XL9555 IO Expander pins (verified from variants/lilygo_twatch_ultra/pins_arduino.h)
static constexpr uint8_t EXP_DRV_EN         = 6;
static constexpr uint8_t EXP_DISP_EN        = 7;
static constexpr uint8_t EXP_TOUCH_RST      = 8;
static constexpr uint8_t EXP_SD_DET         = 10;
static constexpr uint8_t EXP_LORA_RF_SW     = 11; // HIGH = Built-in LoRa antenna

// QSPI clock frequency (MHz)
static constexpr uint32_t DISP_QSPI_MHZ     = 80;

} // namespace BoardConfig
