#pragma once

#include "esp_display.hpp"

namespace jamzero::node {
class NodeController;
class NodeHost;
}  // namespace jamzero::node

namespace jamzero::esp {

class EspI2cBus;

// Starts the touchscreen UI on the DSI panel: the LVGL screens of libs/ui in landscape (640 x 480), driven by the node's
// controller like a remote client, on a task of their own (core 0, low priority, stack in PSRAM). The normal way up has the
// panel's native top edge on the right: a landscape pixel (x, y) is the panel's (y, 639 - x); turned, (479 - y, x). Touch
// comes from the GT911 at I2C 0x14, mapped by a fixed calibration per way up, measured on the first panel.
bool startUi(const DisplayInfo& display, EspI2cBus& i2c, node::NodeHost& host, node::NodeController& controller);
// Any thread: true while the UI task draws a frame (drawing and the copy to the panel); the audio task counts its late
// blocks against it
bool uiDrawing() noexcept;
// Any thread: shows the screen turned by 180 degrees or not (the node's SetScreenTurned); takes effect at the next frame
void setScreenTurned(bool turned);

}  // namespace jamzero::esp
