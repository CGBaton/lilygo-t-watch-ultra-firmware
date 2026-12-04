#pragma once

#include <stdint.h>
#include <stddef.h>
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// CO5300 QSPI AMOLED driver for LilyGO T-Watch Ultra (410x502, Portrait).
// Matches official LilyGoDispQSPI command set, offsets, and DMA bounce-buffer transfer.
class DisplayCO5300 {
public:
    DisplayCO5300();
    ~DisplayCO5300();

    bool begin();
    void end();

    uint16_t width() const { return _width; }
    uint16_t height() const { return _height; }

    // PSRAM full-frame RGB565 backbuffer (already byte-swapped for CO5300 big-endian bus)
    uint16_t *frameBuffer() { return _frameBuf; }

    // Push entire PSRAM backbuffer to CO5300 AMOLED
    void present(bool waitTe = false);

    // Push rectangular region (x1, y1, w, h) — x1 and w must be even for CO5300
    void pushRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels, bool waitTe = false);

    void setBrightness(uint8_t level);
    uint8_t getBrightness() const { return _brightness; }

    void sleep();
    void wakeup();
    bool isSleeping() const { return _sleeping; }

private:
    struct DispCmd {
        uint32_t addr;
        uint8_t param[8];
        uint32_t len; // bit 7 = delay 120ms after command
    };

    void writeCommand(uint32_t cmd, const uint8_t *data, uint32_t length);
    void setAddrWindow(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye);
    void transmitPixels(const uint16_t *pixels, uint32_t pixelCount, bool waitTe);

    spi_device_handle_t _spiDev;
    SemaphoreHandle_t _lock;
    uint16_t *_frameBuf;
    uint16_t *_dmaBounceBuf;
    size_t _dmaBouncePixels;
    uint16_t _width;
    uint16_t _height;
    uint8_t _brightness;
    bool _sleeping;
};
