#include "DisplayST7789.h"
#include "BoardConfig.h"

#include <Arduino.h>
#include <string.h>
#include "esp_heap_caps.h"

namespace {

static constexpr uint8_t CMD_SWRESET = 0x01;
static constexpr uint8_t CMD_SLPIN   = 0x10;
static constexpr uint8_t CMD_SLPOUT  = 0x11;
static constexpr uint8_t CMD_NORON   = 0x13;
static constexpr uint8_t CMD_INVON   = 0x21;
static constexpr uint8_t CMD_DISPOFF = 0x28;
static constexpr uint8_t CMD_DISPON  = 0x29;
static constexpr uint8_t CMD_CASET   = 0x2A;
static constexpr uint8_t CMD_RASET   = 0x2B;
static constexpr uint8_t CMD_RAMWR   = 0x2C;
static constexpr uint8_t CMD_MADCTL  = 0x36;
static constexpr uint8_t CMD_COLMOD  = 0x3A;

static constexpr uint8_t BL_PWM_CHANNEL = 0;
static constexpr uint32_t BL_PWM_FREQ   = 20000;
static constexpr uint8_t BL_PWM_BITS    = 8;

static constexpr size_t DMA_BOUNCE_PIXELS_PRIMARY  = 8192;
static constexpr size_t DMA_BOUNCE_PIXELS_FALLBACK = 2048;

} // namespace

DisplayST7789::DisplayST7789()
    : _spiDev(nullptr),
      _lock(nullptr),
      _frameBuf(nullptr),
      _dmaBounceBuf(nullptr),
      _dmaBouncePixels(0),
      _width(BoardConfig::SCREEN_WIDTH),
      _height(BoardConfig::SCREEN_HEIGHT),
      _brightness(0),
      _sleeping(false) {}

DisplayST7789::~DisplayST7789() {
    end();
}

void DisplayST7789::applyBacklight(uint8_t level) {
    ledcWrite(BL_PWM_CHANNEL, level);
}

bool DisplayST7789::begin() {
    if (_spiDev) return true;

    _lock = xSemaphoreCreateRecursiveMutex();
    if (!_lock) return false;

    pinMode(BoardConfig::PIN_LCD_DC, OUTPUT);
    pinMode(BoardConfig::PIN_LCD_CS, OUTPUT);
    pinMode(BoardConfig::PIN_LCD_RST, OUTPUT);
    digitalWrite(BoardConfig::PIN_LCD_CS, HIGH);
    digitalWrite(BoardConfig::PIN_LCD_DC, HIGH);

    // Keep backlight off during panel reset & init to prevent white flash
    ledcSetup(BL_PWM_CHANNEL, BL_PWM_FREQ, BL_PWM_BITS);
    ledcAttachPin(BoardConfig::PIN_LCD_BL, BL_PWM_CHANNEL);
    applyBacklight(0);

    // Allocate 240x280 RGB565 backbuffer in PSRAM (~131 KB)
    const size_t fbBytes = static_cast<size_t>(_width) * _height * sizeof(uint16_t);
    _frameBuf = static_cast<uint16_t *>(heap_caps_malloc(fbBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!_frameBuf) {
        _frameBuf = static_cast<uint16_t *>(heap_caps_malloc(fbBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (!_frameBuf) {
        Serial.println("[DISP] Failed to allocate framebuffer!");
        return false;
    }
    memset(_frameBuf, 0, fbBytes);

    // DMA-capable internal bounce buffer for high-speed SPI transfers
    _dmaBouncePixels = DMA_BOUNCE_PIXELS_PRIMARY;
    _dmaBounceBuf = static_cast<uint16_t *>(
        heap_caps_aligned_alloc(4, _dmaBouncePixels * sizeof(uint16_t),
                                MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
    if (!_dmaBounceBuf) {
        _dmaBouncePixels = DMA_BOUNCE_PIXELS_FALLBACK;
        _dmaBounceBuf = static_cast<uint16_t *>(
            heap_caps_aligned_alloc(4, _dmaBouncePixels * sizeof(uint16_t),
                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
    }
    if (!_dmaBounceBuf) {
        Serial.println("[DISP] Failed to allocate DMA bounce buffer!");
        return false;
    }

    spi_bus_config_t busCfg = {};
    busCfg.mosi_io_num     = BoardConfig::PIN_LCD_MOSI;
    busCfg.miso_io_num     = -1;
    busCfg.sclk_io_num     = BoardConfig::PIN_LCD_SCK;
    busCfg.quadwp_io_num   = -1;
    busCfg.quadhd_io_num   = -1;
    busCfg.max_transfer_sz = static_cast<int>(_dmaBouncePixels * sizeof(uint16_t) + 16);

    esp_err_t ret = spi_bus_initialize(SPI2_HOST, &busCfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        Serial.printf("[DISP] spi_bus_initialize failed: %d\n", ret);
        return false;
    }

    spi_device_interface_config_t devCfg = {};
    devCfg.clock_speed_hz = BoardConfig::DISP_SPI_MHZ * 1000U * 1000U;
    devCfg.mode           = 0;
    devCfg.spics_io_num   = -1; // manual CS around multi-chunk frame transfer
    devCfg.queue_size     = 4;

    ret = spi_bus_add_device(SPI2_HOST, &devCfg, &_spiDev);
    if (ret != ESP_OK) {
        Serial.printf("[DISP] spi_bus_add_device failed: %d\n", ret);
        return false;
    }

    // Hardware reset ST7789V2
    digitalWrite(BoardConfig::PIN_LCD_RST, HIGH);
    delay(10);
    digitalWrite(BoardConfig::PIN_LCD_RST, LOW);
    delay(20);
    digitalWrite(BoardConfig::PIN_LCD_RST, HIGH);
    delay(120);

    // ST7789V2 240x280 Waveshare 1.69" init sequence
    writeCommand(CMD_SWRESET);
    delay(150);

    writeCommand(CMD_SLPOUT);
    delay(120);

    const uint8_t colmod = 0x55; // 16-bit RGB565
    writeCommand(CMD_COLMOD, &colmod, 1);
    delay(10);

    const uint8_t madctl = 0x00; // Portrait, RGB order
    writeCommand(CMD_MADCTL, &madctl, 1);

    // Porch & gate settings for clean crisp IPS rendering
    static const uint8_t kPorch[5] = {0x0C, 0x0C, 0x00, 0x33, 0x33};
    writeCommand(0xB2, kPorch, sizeof(kPorch));
    const uint8_t gctrl = 0x35;
    writeCommand(0xB7, &gctrl, 1);
    const uint8_t vcom = 0x19;
    writeCommand(0xBB, &vcom, 1);
    const uint8_t lcm = 0x2C;
    writeCommand(0xC0, &lcm, 1);
    const uint8_t vdvvrh = 0x01;
    writeCommand(0xC2, &vdvvrh, 1);
    const uint8_t vrhs = 0x12;
    writeCommand(0xC3, &vrhs, 1);
    const uint8_t vdvs = 0x20;
    writeCommand(0xC4, &vdvs, 1);
    const uint8_t frctrl = 0x0F; // 60Hz
    writeCommand(0xC6, &frctrl, 1);
    static const uint8_t kPwctrl[2] = {0xA4, 0xA1};
    writeCommand(0xD0, kPwctrl, sizeof(kPwctrl));

    writeCommand(CMD_INVON); // IPS panel requires display inversion ON
    delay(10);
    writeCommand(CMD_NORON);
    delay(10);
    writeCommand(CMD_DISPON);
    delay(25);

    // Clear GRAM to pure black before raising backlight
    present(false);
    _sleeping = false;
    return true;
}

void DisplayST7789::end() {
    applyBacklight(0);
    if (_spiDev) {
        spi_bus_remove_device(_spiDev);
        _spiDev = nullptr;
        spi_bus_free(SPI2_HOST);
    }
    if (_dmaBounceBuf) {
        heap_caps_free(_dmaBounceBuf);
        _dmaBounceBuf = nullptr;
    }
    if (_frameBuf) {
        heap_caps_free(_frameBuf);
        _frameBuf = nullptr;
    }
    if (_lock) {
        vSemaphoreDelete(_lock);
        _lock = nullptr;
    }
}

void DisplayST7789::writeCommand(uint8_t cmd, const uint8_t *data, size_t len) {
    if (!_spiDev) return;
    xSemaphoreTakeRecursive(_lock, portMAX_DELAY);

    digitalWrite(BoardConfig::PIN_LCD_CS, LOW);
    digitalWrite(BoardConfig::PIN_LCD_DC, LOW);

    spi_transaction_t t = {};
    t.length    = 8;
    t.tx_buffer = &cmd;
    spi_device_polling_transmit(_spiDev, &t);

    if (data && len > 0) {
        digitalWrite(BoardConfig::PIN_LCD_DC, HIGH);
        spi_transaction_t td = {};
        td.length    = len * 8;
        td.tx_buffer = data;
        spi_device_polling_transmit(_spiDev, &td);
    }

    digitalWrite(BoardConfig::PIN_LCD_CS, HIGH);
    xSemaphoreGiveRecursive(_lock);
}

void DisplayST7789::setAddrWindow(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye) {
    xs += BoardConfig::PANEL_COL_OFFSET;
    xe += BoardConfig::PANEL_COL_OFFSET;
    ys += BoardConfig::PANEL_ROW_OFFSET;
    ye += BoardConfig::PANEL_ROW_OFFSET;

    uint8_t colData[4] = {
        static_cast<uint8_t>(xs >> 8), static_cast<uint8_t>(xs & 0xFF),
        static_cast<uint8_t>(xe >> 8), static_cast<uint8_t>(xe & 0xFF)
    };
    uint8_t rowData[4] = {
        static_cast<uint8_t>(ys >> 8), static_cast<uint8_t>(ys & 0xFF),
        static_cast<uint8_t>(ye >> 8), static_cast<uint8_t>(ye & 0xFF)
    };

    writeCommand(CMD_CASET, colData, 4);
    writeCommand(CMD_RASET, rowData, 4);
}

void DisplayST7789::present(bool waitSync) {
    (void)waitSync;
    if (!_spiDev || !_frameBuf) return;

    xSemaphoreTakeRecursive(_lock, portMAX_DELAY);
    if (spi_device_acquire_bus(_spiDev, portMAX_DELAY) == ESP_OK) {
        setAddrWindow(0, 0, _width - 1, _height - 1);

        digitalWrite(BoardConfig::PIN_LCD_CS, LOW);
        digitalWrite(BoardConfig::PIN_LCD_DC, LOW);
        uint8_t cmd = CMD_RAMWR;
        spi_transaction_t tc = {};
        tc.length    = 8;
        tc.tx_buffer = &cmd;
        spi_device_polling_transmit(_spiDev, &tc);

        digitalWrite(BoardConfig::PIN_LCD_DC, HIGH);
        const uint16_t *src = _frameBuf;
        uint32_t remaining = static_cast<uint32_t>(_width) * _height;
        while (remaining > 0) {
            size_t chunk = (remaining > _dmaBouncePixels) ? _dmaBouncePixels : remaining;
            memcpy(_dmaBounceBuf, src, chunk * sizeof(uint16_t));

            spi_transaction_t td = {};
            td.length    = chunk * 16;
            td.tx_buffer = _dmaBounceBuf;
            spi_device_polling_transmit(_spiDev, &td);

            src       += chunk;
            remaining -= chunk;
        }

        digitalWrite(BoardConfig::PIN_LCD_CS, HIGH);
        spi_device_release_bus(_spiDev);
    }
    xSemaphoreGiveRecursive(_lock);
}

void DisplayST7789::setBrightness(uint8_t level) {
    _brightness = level;
    if (!_sleeping) {
        applyBacklight(level);
    }
}

void DisplayST7789::sleep() {
    if (_sleeping) return;
    applyBacklight(0);
    writeCommand(CMD_DISPOFF);
    delay(10);
    writeCommand(CMD_SLPIN);
    delay(10);
    _sleeping = true;
}

void DisplayST7789::wakeup() {
    if (!_sleeping) return;
    writeCommand(CMD_SLPOUT);
    delay(120);
    writeCommand(CMD_DISPON);
    delay(20);
    _sleeping = false;
    applyBacklight(_brightness);
}
