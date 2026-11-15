#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "audionode/ui/ui_view.hpp"

namespace audionode::desktop {

struct SdlWindowOptions {
    std::string title = "Audio Node";
    float scale = 1.0f;               // window size relative to the panel
    uint32_t exitAfterMs = 0;         // closes by itself (smoke tests); 0 = until the window is closed
    std::string screenshotPrefix = "audio-node";  // the S key writes <prefix>-<n>.png
};

// Shows the UI in an SDL window (touch = mouse, Esc quits) until it is closed. `frame(elapsedMs)` runs once per rendered frame,
// before the view is drawn: it advances the UI (UiView::update) and whatever the owner steps with it. Elapsed time is capped at 50 ms.
// Returns a process exit code.
int runSdlWindow(ui::UiView& view, const SdlWindowOptions& options, const std::function<void(uint32_t)>& frame);

}  // namespace audionode::desktop
