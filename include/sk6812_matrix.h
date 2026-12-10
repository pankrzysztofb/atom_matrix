#pragma once

#include <stdint.h>

// Sprzętowy sterownik matrycy 5×5 SK6812 (M5Atom Matrix) na SPI2 + DMA.
// Cała ramka (25 diod + reset) leci w jednym transferze DMA bez przerwań CPU,
// dzięki czemu Bluetooth i zapisy LittleFS nie powodują losowych błysków diod.
class Sk6812Matrix {
public:
    static constexpr int kNumLeds = 25;

    bool begin(int gpioPin);
    void setBrightness(uint8_t brightness);
    void clear();
    void fill(uint32_t color, int first = 0, int count = kNumLeds);
    void setPixelColor(int index, uint32_t color);
    void show();

    static constexpr uint32_t Color(uint8_t r, uint8_t g, uint8_t b) {
        return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    }

private:
    uint8_t rgb_[kNumLeds * 3] = {0};
    uint8_t brightness_ = 255;
    uint8_t *dmaBuf_ = nullptr;
    void *spiHandle_ = nullptr;
    bool ready_ = false;
};
