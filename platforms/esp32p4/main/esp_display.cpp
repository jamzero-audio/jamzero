#include "esp_display.hpp"

#include <cstring>

#include "esp_cache.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_shield.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace jamzero::esp {

namespace {

constexpr uint8_t kPanelMcu = 0x45;  // the panel's power and backlight controller
constexpr uint32_t kWidth = 480;
constexpr uint32_t kHeight = 640;

// The MCU's power-up writes, as Waveshare's esp_lcd_dsi component (v2.0.0) sends them for this panel (registers undocumented)
constexpr uint8_t kMcuInit[][2] = {{0xc0, 0x01}, {0xc2, 0x01}, {0xac, 0x01}, {0xab, 0x00}, {0xaa, 0x01}, {0xad, 0x01}};

bool fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

}  // namespace

bool startDisplay(EspI2cBus& i2c, DisplayInfo& info, std::string* error) {
    info.i2cDevices.clear();
    for (uint8_t a = 0x08; a < 0x78; ++a) {
        if (i2c.probe(a)) info.i2cDevices.push_back(a);
    }
    if (!i2c.probe(kPanelMcu)) return fail(error, "no display (nothing answers at I2C 0x45)");
    for (const auto& w : kMcuInit) {
        if (!i2c.writeRegister(kPanelMcu, w[0], w[1])) return fail(error, "display MCU write failed");
    }
    vTaskDelay(pdMS_TO_TICKS(1000));  // Waveshare's driver waits this long before talking DSI (ASSUMED needed)

    // The MIPI D-PHY is powered by the P4's LDO channel 3 at 2.5 V
    esp_ldo_channel_config_t ldo = {};
    ldo.chan_id = 3;
    ldo.voltage_mv = 2500;
    esp_ldo_channel_handle_t phyPower = nullptr;
    if (esp_ldo_acquire_channel(&ldo, &phyPower) != ESP_OK) return fail(error, "MIPI PHY power (LDO 3)");

    esp_lcd_dsi_bus_config_t bus = {};
    bus.bus_id = 0;
    bus.num_data_lanes = 2;
    bus.phy_clk_src = MIPI_DSI_PHY_PLLREF_CLK_SRC_DEFAULT;
    bus.lane_bit_rate_mbps = 1250;  // Waveshare's setting for its DSI panels
    esp_lcd_dsi_bus_handle_t dsi = nullptr;
    if (esp_lcd_new_dsi_bus(&bus, &dsi) != ESP_OK) return fail(error, "MIPI DSI bus");

    esp_lcd_dbi_io_config_t dbi = {};
    dbi.virtual_channel = 0;
    dbi.lcd_cmd_bits = 8;
    dbi.lcd_param_bits = 8;
    esp_lcd_panel_io_handle_t io = nullptr;
    if (esp_lcd_new_panel_io_dbi(dsi, &dbi, &io) != ESP_OK) return fail(error, "MIPI DBI command IO");

    // Timings of Waveshare's DSI_PANEL_DPI_2_8_INCH_CONFIG: 48 MHz pixel clock, about 58 frames per second
    esp_lcd_dpi_panel_config_t dpi = {};
    dpi.virtual_channel = 0;
    dpi.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT;
    dpi.dpi_clock_freq_mhz = 48;
    dpi.in_color_format = LCD_COLOR_FMT_RGB565;
    dpi.num_fbs = 1;
    dpi.video_timing.h_size = kWidth;
    dpi.video_timing.v_size = kHeight;
    dpi.video_timing.hsync_back_porch = 150;
    dpi.video_timing.hsync_pulse_width = 150;
    dpi.video_timing.hsync_front_porch = 50;
    dpi.video_timing.vsync_back_porch = 50;
    dpi.video_timing.vsync_pulse_width = 150;
    dpi.video_timing.vsync_front_porch = 150;
    esp_lcd_panel_handle_t panel = nullptr;
    if (esp_lcd_new_panel_dpi(dsi, &dpi, &panel) != ESP_OK) return fail(error, "MIPI DPI panel");
    // Draws are copied into the frame buffer by the 2D DMA: the CPU never streams the frame buffer through the shared L2 cache
    if (esp_lcd_dpi_panel_enable_dma2d(panel) != ESP_OK) return fail(error, "DMA2D for the panel");

    // Sleep out, display on: the panel's whole command sequence in Waveshare's driver
    if (esp_lcd_panel_io_tx_param(io, 0x11, nullptr, 0) != ESP_OK) return fail(error, "panel sleep-out command");
    vTaskDelay(pdMS_TO_TICKS(120));
    if (esp_lcd_panel_io_tx_param(io, 0x29, nullptr, 0) != ESP_OK) return fail(error, "panel display-on command");
    vTaskDelay(pdMS_TO_TICKS(20));
    if (esp_lcd_panel_init(panel) != ESP_OK) return fail(error, "DPI refresh start");

    void* fb = nullptr;
    if (esp_lcd_dpi_panel_get_frame_buffer(panel, 1, &fb) != ESP_OK || !fb) return fail(error, "no frame buffer");
    info.width = kWidth;
    info.height = kHeight;
    info.frameBuffer = static_cast<uint16_t*>(fb);
    info.panel = panel;
    // Black until the UI draws (the buffer holds whatever PSRAM had); the DPI DMA reads PSRAM, so write the cache back
    const size_t bytes = kWidth * kHeight * sizeof(uint16_t);
    std::memset(fb, 0, bytes);
    esp_cache_msync(fb, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    return true;
}

}  // namespace jamzero::esp
