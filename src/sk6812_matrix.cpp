#include "sk6812_matrix.h"

#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <string.h>

namespace {

// 80 MHz APB / 25 = dokładnie 3,200 MHz (312,5 ns na bit SPI).
// Każdy bit SK6812 to 4 bity SPI (1,25 µs = 800 kHz):
//   '0' -> 0b1000 (0x8): 312,5 ns HIGH, 937,5 ns LOW  (spec SK6812: 300 / 900 ns)
//   '1' -> 0b1100 (0xC): 625,0 ns HIGH, 625,0 ns LOW  (spec SK6812: 600 / 600 ns)
constexpr int kSpiClockHz = 3200000;
constexpr size_t kLeadZeroBytes = 32;   // 80 µs LOW przed pierwszym bitem
constexpr size_t kTrailZeroBytes = 40;  // 100 µs LOW latch/reset (spec >= 80 µs)
constexpr size_t kDataBytes = Sk6812Matrix::kNumLeds * 3 * 4;
constexpr size_t kDmaBufBytes = kLeadZeroBytes + kDataBytes + kTrailZeroBytes;

// Tablica kodowania par bitów (MSB first) na 1 bajt SPI:
//   00 -> 0x88, 01 -> 0x8C, 10 -> 0xC8, 11 -> 0xCC
constexpr uint8_t kPairEncode[4] = {0x88, 0x8C, 0xC8, 0xCC};

void encodeByte(uint8_t val, uint8_t *out) {
    out[0] = kPairEncode[(val >> 6) & 0x03];
    out[1] = kPairEncode[(val >> 4) & 0x03];
    out[2] = kPairEncode[(val >> 2) & 0x03];
    out[3] = kPairEncode[val & 0x03];
}

}  // namespace

bool Sk6812Matrix::begin(int gpioPin) {
    if (ready_) return true;

    dmaBuf_ = static_cast<uint8_t *>(heap_caps_calloc(1, kDmaBufBytes, MALLOC_CAP_DMA));
    if (!dmaBuf_) return false;

    spi_bus_config_t busCfg = {};
    busCfg.mosi_io_num = gpioPin;
    busCfg.miso_io_num = -1;
    busCfg.sclk_io_num = -1;
    busCfg.quadwp_io_num = -1;
    busCfg.quadhd_io_num = -1;
    busCfg.data4_io_num = -1;
    busCfg.data5_io_num = -1;
    busCfg.data6_io_num = -1;
    busCfg.data7_io_num = -1;
    busCfg.max_transfer_sz = (int)kDmaBufBytes;

    esp_err_t err = spi_bus_initialize(SPI2_HOST, &busCfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        heap_caps_free(dmaBuf_);
        dmaBuf_ = nullptr;
        return false;
    }

    spi_device_interface_config_t devCfg = {};
    devCfg.clock_speed_hz = kSpiClockHz;
    devCfg.mode = 0;
    devCfg.spics_io_num = -1;
    devCfg.queue_size = 1;

    spi_device_handle_t handle = nullptr;
    err = spi_bus_add_device(SPI2_HOST, &devCfg, &handle);
    if (err != ESP_OK) {
        heap_caps_free(dmaBuf_);
        dmaBuf_ = nullptr;
        return false;
    }

    spiHandle_ = handle;
    ready_ = true;
    clear();
    return true;
}

void Sk6812Matrix::setBrightness(uint8_t brightness) {
    brightness_ = brightness;
}

void Sk6812Matrix::clear() {
    memset(rgb_, 0, sizeof(rgb_));
}

void Sk6812Matrix::fill(uint32_t color, int first, int count) {
    if (first < 0) first = 0;
    int end = first + count;
    if (end > kNumLeds) end = kNumLeds;
    for (int i = first; i < end; i++) {
        setPixelColor(i, color);
    }
}

void Sk6812Matrix::setPixelColor(int index, uint32_t color) {
    if (index < 0 || index >= kNumLeds) return;
    rgb_[index * 3 + 0] = (uint8_t)((color >> 16) & 0xffu);
    rgb_[index * 3 + 1] = (uint8_t)((color >> 8) & 0xffu);
    rgb_[index * 3 + 2] = (uint8_t)(color & 0xffu);
}

void Sk6812Matrix::show() {
    if (!ready_ || !dmaBuf_ || !spiHandle_) return;

    memset(dmaBuf_, 0, kLeadZeroBytes);
    uint8_t *dst = dmaBuf_ + kLeadZeroBytes;
    const uint16_t scale = (uint16_t)brightness_ + 1u;

    for (int i = 0; i < kNumLeds; i++) {
        uint8_t r = (uint8_t)((rgb_[i * 3 + 0] * scale) >> 8);
        uint8_t g = (uint8_t)((rgb_[i * 3 + 1] * scale) >> 8);
        uint8_t b = (uint8_t)((rgb_[i * 3 + 2] * scale) >> 8);
        // Kolejność bajtów SK6812/WS2812: G, R, B
        encodeByte(g, dst);
        encodeByte(r, dst + 4);
        encodeByte(b, dst + 8);
        dst += 12;
    }
    memset(dst, 0, kTrailZeroBytes);

    spi_transaction_t trans = {};
    trans.length = kDmaBufBytes * 8;
    trans.tx_buffer = dmaBuf_;
    spi_device_transmit(static_cast<spi_device_handle_t>(spiHandle_), &trans);
}
