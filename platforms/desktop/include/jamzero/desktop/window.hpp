#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "jamzero/ui/ui_view.hpp"

namespace jamzero::desktop {

struct WindowOptions {
    std::string title = "JamZero";
    float scale = 1.0f;               // window size relative to the panel (on top of the display's own scale factor)
    uint32_t exitAfterMs = 0;         // closes by itself (smoke tests); 0 = until the window is closed
    // The screens are laid out for the window's size, at the density of the display it is on, instead of the panel enlarged as a
    // picture. The view's size at the start is then the smallest the screens are laid out for (a smaller window shrinks them);
    // `width` and `height` are the window's first size, in the same units (points), before `scale`
    bool responsive = false;
    uint32_t width = 1200, height = 700;
    std::string screenshotPrefix;     // the S key writes <prefix>-<n>.png; empty = it does nothing
};

// Shows the UI in a native window (Pugl + OpenGL; touch = mouse) until it is closed. The window can be resized: the
// panel keeps its aspect ratio in it, or the screens follow its size (`responsive`). `frame(elapsedMs)` runs about 60 times a second, before the view is drawn: it advances the UI
// (UiView::update) and whatever the owner steps with it. Elapsed time is capped at 50 ms. Returns a process exit code.
int runWindow(ui::UiView& view, const WindowOptions& options, const std::function<void(uint32_t)>& frame);

// The same UI as a child view of a host window (a plugin editor). The host owns the parent (an NSView on macOS, an HWND on
// Windows) and the run loop: a timer of the view calls `frame(elapsedMs)` about 60 times a second and redraws. Sizes are in the
// host's units (points on macOS); the panel keeps its aspect ratio inside whatever size the host gives. Main thread only.
class EmbeddedView {
public:
    EmbeddedView(ui::UiView& view, std::function<void(uint32_t)> frame);
    ~EmbeddedView();

    EmbeddedView(const EmbeddedView&) = delete;
    EmbeddedView& operator=(const EmbeddedView&) = delete;

    // Creates the child view inside `parent`; false with a reason
    bool attach(void* parent, uint32_t width, uint32_t height, std::string* error = nullptr);
    void setSize(uint32_t width, uint32_t height);
    void setVisible(bool visible);
    // Handles pending window system events where the host does not dispatch them itself (X11); harmless elsewhere
    void idle();
    void detach();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jamzero::desktop
