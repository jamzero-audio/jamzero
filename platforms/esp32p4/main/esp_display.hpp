#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace jamzero::esp {

class EspI2cBus;

// The Waveshare 2.8inch DSI LCD on the dev board's DISPLAY connector: 480 x 640 portrait panel, MIPI DSI 2 lanes, RGB565
// frame buffer in PSRAM refreshed by the DPI DMA; its power and backlight sit behind a small MCU at I2C 0x45 on the shield's bus
struct DisplayInfo {
    std::vector<uint8_t> i2cDevices;  // every address that answered on the shared I2C bus (codec, display MCU, touch)
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t* frameBuffer = nullptr;  // width x height RGB565, PSRAM
    void* panel = nullptr;            // esp_lcd_panel_handle_t: draws go through its DMA2D copy (no CPU cache traffic)
};

// Powers the panel and starts its refresh; false (with the reason) when no panel answers: the node runs without a display
bool startDisplay(EspI2cBus& i2c, DisplayInfo& info, std::string* error);

}  // namespace jamzero::esp
