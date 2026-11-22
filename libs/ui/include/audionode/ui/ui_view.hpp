#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "audionode/ui/presenter.hpp"

namespace audionode::ui {

enum class Theme : uint8_t { Dark, Light };

struct UiConfig {
    uint32_t width = 640;  // landscape by default; 480 x 640 gives the panel's native portrait
    uint32_t height = 480;
    Theme theme = Theme::Dark;
    // LVGL's clock follows the wall clock instead of the time given to update(): needed when several views run at once
    // (plugin editors), whose updates would otherwise add up
    bool realTimeClock = false;
};

// LVGL 9 view of a UiPresenter, rendered by software into an in-memory framebuffer. The platform shows the pixels
// (desktop window, DSI panel) and feeds the touch position; nothing here knows about the audio or network code.
// LVGL is a process-wide singleton: several UiViews may exist (each has its own display and pointer, and draws its own
// framebuffer), but all calls come from one thread, and with more than one view UiConfig::realTimeClock must be set.
class UiView {
public:
    UiView(UiPresenter& presenter, UiConfig config = {});
    ~UiView();

    UiView(const UiView&) = delete;
    UiView& operator=(const UiView&) = delete;

    // Latest touch position in pixels and whether the finger is down
    void setPointer(int x, int y, bool pressed);

    // Advances UI time, handles input, refreshes the presenter and renders; true when the framebuffer changed
    bool update(uint32_t elapsedMs);

    uint32_t width() const;
    uint32_t height() const;
    // width * height pixels, 0xAARRGGBB with the alpha byte unused
    const uint32_t* pixels() const;

    // Screen position of a named widget (test and automation hook, e.g. "nav_presets", "preset_row_1", "volume_slider")
    bool widgetBounds(const std::string& name, int& x, int& y, int& w, int& h) const;

    // Screen position of a key of the on-screen keyboard as it is labeled now ("a", "ABC", "1#", or "<backspace>", "<ok>", "<close>"); false when no keyboard is shown
    bool keyboardKeyBounds(const std::string& key, int& x, int& y, int& w, int& h) const;

    // LVGL memory pool: total size and the most that was ever in use at once (bytes); an exhausted pool halts LVGL
    static void poolUsage(size_t& totalBytes, size_t& peakUsedBytes);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace audionode::ui
