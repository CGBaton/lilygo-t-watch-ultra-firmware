#include "DisplayCO5300.h"
#include "BoardConfig.h"

#include <Arduino.h>
#include <string.h>
#include "esp_heap_caps.h"

namespace {

static constexpr uint8_t CMD_SLPIN      = 0x10;
static constexpr uint8_t CMD_SLPOUT     = 0x11;
static constexpr uint8_t CMD_CASET      = 0x2A;
static constexpr uint8_t CMD_RASET      = 0x2B;
static constexpr uint8_t CMD_RAMWR      = 0x2C;
static constexpr uint8_t CMD_DISPON     = 0x29;
static constexpr uint8_t CMD_MADCTL     = 0x36;
static constexpr uint8_t CMD_BRIGHTNESS = 0x51;

static constexpr size_t DMA_BOUNCE_PIXELS_PRIMARY  = 16384;
static constexpr size_t DMA_BOUNCE_PIXELS_FALLBACK = 4096;

static SemaphoreHandle_t s_teSem = nullptr;

static void IRAM_ATTR dispTeIsr() {
    BaseType_t woken = pdFALSE;
    if (s_teSem) {
        xSemaphoreGiveFromISR(s_teSem, &woken);
        if (woken) {
            portYIELD_FROM_ISR();
        }
    }
}

// Official CO5300 2.06" 410x502 init table from Xinyuan-LilyGO/LilyGoLib (LilyGoWatchUltra.cpp)
static const struct {
    uint32_t addr;
    uint8_t param[4];
    uint32_t len;
} kCo5300InitCmds[] = {
    {0xFE, {0x00},                   0x01},
    {0xC4, {0x80},                   0x01},
    {0x3A, {0x55},                   0x01}, // 16-bit RGB565
    {0x35, {0x00},                   0x01}, // TE signal on
    {0x53, {0x20},                   0x01}, // Brightness control enable
    {0x63, {0xFF},                   0x01}, // HBM brightness max
    {0x2A, {0x00, 0x16, 0x01, 0xAF}, 0x04}, // Columns 22..431 (410px)
    {0x2B, {0x00, 0x00, 0x01, 0xF5}, 0x04}, // Rows 0..501 (502px)
    {0x11, {0x00},                   0x80}, // Sleep out + 120ms delay
    {0x29, {0x00},                   0x80}, // Display on + 120ms delay
    {0x51, {0x00},                   0x01}, // Initial brightness 0 (ramped by boot splash)
};

} // namespace

DisplayCO5300::DisplayCO5300()
    : _spiDev(nullptr),
      _lock(nullptr),
      _frameBuf(nullptr),
      _dmaBounceBuf(nullptr),
      _dmaBouncePixels(0),
      _width(BoardConfig::SCREEN_WIDTH),
      _height(BoardConfig::SCREEN_HEIGHT),
      _brightness(0),
      _sleeping(false) {}

DisplayCO5300::~DisplayCO5300() {
    end();
}

bool DisplayCO5300::begin() {
    if (_spiDev) {
        return true;
    }

    _lock = xSemaphoreCreateRecursiveMutex();
    if (!_lock) {
        return false;
    }

    pinMode(BoardConfig::PIN_DISP_CS, OUTPUT);
    digitalWrite(BoardConfig::PIN_DISP_CS, HIGH);

    // Optional TE sync semaphore
    if (!s_teSem) {
        s_teSem = xSemaphoreCreateBinary();
    }
    pinMode(BoardConfig::PIN_DISP_TE, INPUT);
    attachInterrupt(BoardConfig::PIN_DISP_TE, dispTeIsr, RISING);

    // Allocate 410x502 RGB565 backbuffer in PSRAM (~411 KB)
    const size_t fbBytes = static_cast<size_t>(_width) * _height * sizeof(uint16_t);
    _frameBuf = static_cast<uint16_t *>(heap_caps_malloc(fbBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!_frameBuf) {
        _frameBuf = static_cast<uint16_t *>(ps_malloc(fbBytes));
    }
    if (!_frameBuf) {
        Serial.println("[DISP] Failed to allocate PSRAM framebuffer!");
        return false;
    }
    memset(_frameBuf, 0, fbBytes);

    // Allocate DMA-capable internal RAM bounce buffer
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
        Serial.println("[DISP] Failed to allocate internal DMA bounce buffer!");
        return false;
    }

    spi_bus_config_t busCfg = {};
    busCfg.data0_io_num = BoardConfig::PIN_DISP_D0;
    busCfg.data1_io_num = BoardConfig::PIN_DISP_D1;
    busCfg.sclk_io_num  = BoardConfig::PIN_DISP_SCK;
    busCfg.data2_io_num = BoardConfig::PIN_DISP_D2;
    busCfg.data3_io_num = BoardConfig::PIN_DISP_D3;
    busCfg.data4_io_num = -1;
    busCfg.data5_io_num = -1;
    busCfg.data6_io_num = -1;
    busCfg.data7_io_num = -1;
    busCfg.max_transfer_sz = 0x40000 + 8;
    busCfg.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_GPIO_PINS;

    esp_err_t ret = spi_bus_initialize(SPI3_HOST, &busCfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        Serial.printf("[DISP] spi_bus_initialize failed: %d\n", ret);
        return false;
    }

    spi_device_interface_config_t devCfg = {};
    devCfg.command_bits   = 8;
    devCfg.address_bits   = 24;
    devCfg.mode           = SPI_MODE0;
    devCfg.clock_speed_hz = BoardConfig::DISP_QSPI_MHZ * 1000U * 1000U;
    devCfg.spics_io_num   = -1; // Manual CS control matching LilyGoDispQSPI
    devCfg.flags          = SPI_DEVICE_HALFDUPLEX;
    devCfg.queue_size     = 17;

    ret = spi_bus_add_device(SPI3_HOST, &devCfg, &_spiDev);
    if (ret != ESP_OK) {
        Serial.printf("[DISP] spi_bus_add_device failed: %d\n", ret);
        return false;
    }

    // Send official CO5300 init sequence twice (matches LilyGoDispQSPI::init)
    const size_t cmdCount = sizeof(kCo5300InitCmds) / sizeof(kCo5300InitCmds[0]);
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < cmdCount; ++i) {
            writeCommand(kCo5300InitCmds[i].addr, kCo5300InitCmds[i].param, kCo5300InitCmds[i].len & 0x1F);
            if (kCo5300InitCmds[i].len & 0x80) {
                delay(120);
            }
        }
    }

    // Portrait orientation (rotation 0: RGB, 410x502, offset_x=22, offset_y=0)
    uint8_t madctl = 0x00;
    writeCommand(CMD_MADCTL, &madctl, 1);

    // Clear panel RAM to pure black before turning brightness up
    present(false);
    _sleeping = false;
    return true;
}

void DisplayCO5300::end() {
    detachInterrupt(BoardConfig::PIN_DISP_TE);
    if (_spiDev) {
        spi_bus_remove_device(_spiDev);
        _spiDev = nullptr;
        spi_bus_free(SPI3_HOST);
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
    if (s_teSem) {
        vSemaphoreDelete(s_teSem);
        s_teSem = nullptr;
    }
}

void DisplayCO5300::writeCommand(uint32_t cmd, const uint8_t *data, uint32_t length) {
    if (!_spiDev) {
        return;
    }
    xSemaphoreTakeRecursive(_lock, portMAX_DELAY);

    digitalWrite(BoardConfig::PIN_DISP_CS, LOW);
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.flags = SPI_TRANS_MULTILINE_CMD | SPI_TRANS_MULTILINE_ADDR;
    t.cmd   = 0x02;
    t.addr  = cmd << 8;
    if (length > 0 && data) {
        t.tx_buffer = data;
        t.length    = 8 * length;
    }
    spi_device_polling_transmit(_spiDev, &t);
    digitalWrite(BoardConfig::PIN_DISP_CS, HIGH);

    xSemaphoreGiveRecursive(_lock);
}

void DisplayCO5300::setAddrWindow(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye) {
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

void DisplayCO5300::transmitPixels(const uint16_t *pixels, uint32_t pixelCount, bool waitTe) {
    if (!_spiDev || !pixels || pixelCount == 0) {
        return;
    }

    if (waitTe && s_teSem) {
        while (xSemaphoreTake(s_teSem, 0) == pdTRUE) {}
        xSemaphoreTake(s_teSem, pdMS_TO_TICKS(18));
    }

    digitalWrite(BoardConfig::PIN_DISP_CS, LOW);

    bool firstChunk = true;
    const uint16_t *src = pixels;
    uint32_t remaining = pixelCount;

    while (remaining > 0) {
        size_t chunkPixels = remaining > _dmaBouncePixels ? _dmaBouncePixels : remaining;
        memcpy(_dmaBounceBuf, src, chunkPixels * sizeof(uint16_t));

        spi_transaction_ext_t t;
        memset(&t, 0, sizeof(t));
        if (firstChunk) {
            t.base.flags = SPI_TRANS_MODE_QIO;
            t.base.cmd   = 0x32;
            t.base.addr  = 0x002C00;
            firstChunk   = false;
        } else {
            t.base.flags = SPI_TRANS_MODE_QIO |
                           SPI_TRANS_VARIABLE_CMD |
                           SPI_TRANS_VARIABLE_ADDR |
                           SPI_TRANS_VARIABLE_DUMMY;
            t.command_bits = 0;
            t.address_bits = 0;
            t.dummy_bits   = 0;
        }
        t.base.tx_buffer = _dmaBounceBuf;
        t.base.length    = chunkPixels * 16;

        spi_device_polling_transmit(_spiDev, reinterpret_cast<spi_transaction_t *>(&t));

        src       += chunkPixels;
        remaining -= chunkPixels;
    }

    digitalWrite(BoardConfig::PIN_DISP_CS, HIGH);
}

void DisplayCO5300::pushRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels, bool waitTe) {
    if (!_spiDev || !pixels || w == 0 || h == 0) {
        return;
    }
    xSemaphoreTakeRecursive(_lock, portMAX_DELAY);
    if (spi_device_acquire_bus(_spiDev, portMAX_DELAY) == ESP_OK) {
        setAddrWindow(x, y, x + w - 1, y + h - 1);
        transmitPixels(pixels, static_cast<uint32_t>(w) * h, waitTe);
        spi_device_release_bus(_spiDev);
    }
    xSemaphoreGiveRecursive(_lock);
}

void DisplayCO5300::present(bool waitTe) {
    if (!_frameBuf) {
        return;
    }
    pushRect(0, 0, _width, _height, _frameBuf, waitTe);
}

void DisplayCO5300::setBrightness(uint8_t level) {
    _brightness = level;
    writeCommand(CMD_BRIGHTNESS, &level, 1);
}

void DisplayCO5300::sleep() {
    if (_sleeping) {
        return;
    }
    uint8_t zero = 0;
    writeCommand(CMD_BRIGHTNESS, &zero, 1);
    writeCommand(CMD_SLPIN, nullptr, 0);
    _sleeping = true;
}

void DisplayCO5300::wakeup() {
    if (!_sleeping) {
        return;
    }
    writeCommand(CMD_SLPOUT, nullptr, 0);
    delay(120);
    writeCommand(CMD_DISPON, nullptr, 0);
    delay(20);
    uint8_t lvl = _brightness;
    writeCommand(CMD_BRIGHTNESS, &lvl, 1);
    _sleeping = false;
}
