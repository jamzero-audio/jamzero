#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "audionode/ui/ui_view.hpp"

namespace audionode::desktop {

struct WindowOptions {
    std::string title = "Audio Node";
    float scale = 1.0f;               // window size relative to the panel (on top of the display's own scale factor)
    uint32_t exitAfterMs = 0;         // closes by itself (smoke tests); 0 = until the window is closed
    std::string screenshotPrefix = "audio-node";  // the S key writes <prefix>-<n>.png
};

// Shows the UI in a native window (Pugl + OpenGL; touch = mouse, Esc quits) until it is closed. The window can be resized and
// keeps the panel's aspect ratio. `frame(elapsedMs)` runs about 60 times a second, before the view is drawn: it advances the UI
// (UiView::update) and whatever the owner steps with it. Elapsed time is capped at 50 ms. Returns a process exit code.
int runWindow(ui::UiView& view, const WindowOptions& options, const std::function<void(uint32_t)>& frame);

}  // namespace audionode::desktop
