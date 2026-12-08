#pragma once

#include <stdint.h>
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

class DisplayST7789 {
public:
    DisplayST7789();
    ~DisplayST7789();

    bool begin();
    void end();

    uint16_t width() const  { return _width; }
    uint16_t height() const { return _height; }
    uint16_t *frameBuffer() { return _frameBuf; }

    void present(bool waitSync = false);
    void setBrightness(uint8_t level); // 0..255 PWM on LCD_BL
    uint8_t brightness() const { return _brightness; }

    void sleep();
    void wakeup();
    bool isSleeping() const { return _sleeping; }

private:
    void writeCommand(uint8_t cmd, const uint8_t *data = nullptr, size_t len = 0);
    void setAddrWindow(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye);
    void applyBacklight(uint8_t level);

    spi_device_handle_t _spiDev;
    SemaphoreHandle_t   _lock;
    uint16_t           *_frameBuf;
    uint16_t           *_dmaBounceBuf;
    size_t              _dmaBouncePixels;
    uint16_t            _width;
    uint16_t            _height;
    uint8_t             _brightness;
    bool                _sleeping;
};
