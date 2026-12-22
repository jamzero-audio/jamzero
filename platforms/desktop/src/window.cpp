#include "jamzero/desktop/window.hpp"

#include "jamzero/windows_api.hpp"  // before Pugl, which includes windows.h

#include <pugl/gl.h>
#include <pugl/pugl.h>

#if defined(__APPLE__)
#include <OpenGL/gl.h>
#elif defined(_WIN32)
#include <GL/gl.h>
#else
#include <GL/gl.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "jamzero/desktop/png_io.hpp"

// OpenGL 1.2 names that the Windows 1.1 headers lack
#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace jamzero::desktop {

namespace {

constexpr uintptr_t kFrameTimer = 1;
constexpr double kFramePeriod = 1.0 / 60.0;

}  // namespace

// What a Pugl view showing a UiView needs, reached from Pugl's event callback: the standalone window and the plugin view share it
struct WindowState {
    ui::UiView* view = nullptr;
    const WindowOptions* options = nullptr;  // null in a plugin view (no keys, no time limit)
    std::function<void(uint32_t)> frame;
    PuglWorld* world = nullptr;
    GLuint texture = 0;
    bool textureReady = false;
    uint32_t textureWidth = 0, textureHeight = 0;
    uint64_t uploaded = 0;  // UiView::frames() of the pixels in the texture
    double minWidth = 0, minHeight = 0;  // responsive: the smallest size the screens are laid out for, in points
    bool quit = false;
    bool pressed = false;
    int shots = 0;
    double width = 0, height = 0;  // view size in pixels
    double last = 0, started = 0;
    // A plugin view: its size in the host's units, and the pixels per unit it was last sized with
    bool embedded = false;
    double logicalWidth = 0, logicalHeight = 0;
    double scale = 1.0;

    // Where the panel is drawn inside the view: the largest rectangle with the panel's aspect ratio, centred
    void panelRect(double& x, double& y, double& w, double& h) const {
        const double pw = view->width(), ph = view->height();
        const double s = std::min(width / pw, height / ph);
        w = pw * s;
        h = ph * s;
        x = (width - w) * 0.5;
        y = (height - h) * 0.5;
    }

    // Responsive: lays the screens out for the view's size in pixels, at the display's density
    void fit(PuglView* pv) {
        if (!options || !options->responsive || width < 1 || height < 1) return;
        double density = std::max(1.0, puglGetScaleFactor(pv)) * options->scale;
        const double most = std::min(width / minWidth, height / minHeight);
        // A window under the smallest size shrinks the screens, by steps: each density has its own fonts
        if (most < density) density = std::max(0.25, std::floor(most * 8.0) / 8.0);
        view->resize(static_cast<uint32_t>(width), static_cast<uint32_t>(height), static_cast<float>(density));
    }

    // Window coordinates to panel pixels (clamped, so a drag that leaves the panel keeps its last edge)
    void pointer(double wx, double wy) {
        double x, y, w, h;
        panelRect(x, y, w, h);
        if (w <= 0 || h <= 0) return;
        const double lx = std::clamp((wx - x) * view->width() / w, 0.0, view->width() - 1.0);
        const double ly = std::clamp((wy - y) * view->height() / h, 0.0, view->height() - 1.0);
        view->setPointer(static_cast<int>(lx), static_cast<int>(ly), pressed);
    }

    // A trackpad or a wheel; `dy` in Pugl's steps, times the display's scale factor
    void scroll(double wx, double wy, double dy) {
#if defined(__APPLE__)
        constexpr double kStep = 20.0;  // Pugl divides the trackpad's points by 20
#else
        constexpr double kStep = 60.0;  // one notch of a wheel, in points (ASSUMED comfortable)
#endif
        double x, y, w, h;
        panelRect(x, y, w, h);
        if (w < 1 || h < 1 || wx < x || wy < y || wx >= x + w || wy >= y + h) return;
        view->scroll(static_cast<int>((wx - x) * view->width() / w), static_cast<int>((wy - y) * view->height() / h),
                     static_cast<float>(dy * kStep * view->height() / h));
    }

    void draw() {
        const GLsizei pw = static_cast<GLsizei>(view->width()), ph = static_cast<GLsizei>(view->height());
        if (textureReady && (textureWidth != view->width() || textureHeight != view->height())) {
            glDeleteTextures(1, &texture);
            textureReady = false;
        }
        const bool fresh = !textureReady;
        if (!textureReady) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pw, ph, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
            textureWidth = view->width();
            textureHeight = view->height();
            textureReady = true;
        }
        double x, y, w, h;
        panelRect(x, y, w, h);
        // Nearest at a whole scale keeps the panel's pixels sharp; any other scale is smoothed
        const bool whole = std::fabs(w / pw - std::round(w / pw)) < 1e-6;
        glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0, width, height, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, whole ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, whole ? GL_NEAREST : GL_LINEAR);
        // LVGL's 32-bit pixels are B, G, R, A in memory
        if (fresh || uploaded != view->frames()) {
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pw, ph, GL_BGRA, GL_UNSIGNED_BYTE, view->pixels());
            uploaded = view->frames();
        }
        glColor4f(1.f, 1.f, 1.f, 1.f);
        glBegin(GL_QUADS);
        glTexCoord2f(0.f, 0.f);
        glVertex2d(x, y);
        glTexCoord2f(1.f, 0.f);
        glVertex2d(x + w, y);
        glTexCoord2f(1.f, 1.f);
        glVertex2d(x + w, y + h);
        glTexCoord2f(0.f, 1.f);
        glVertex2d(x, y + h);
        glEnd();
        glDisable(GL_TEXTURE_2D);
    }

    void tick(PuglView* pv) {
        // A plugin view follows the pixel density of the screen it ended up on (unknown before the host put it in a window)
        if (embedded) {
            const double now = puglGetScaleFactor(pv);
            if (now > 0.0 && std::fabs(now - scale) > 0.01) {
                scale = now;
                puglSetSizeHint(pv, PUGL_CURRENT_SIZE, static_cast<PuglSpan>(std::lround(logicalWidth * scale)),
                                static_cast<PuglSpan>(std::lround(logicalHeight * scale)));
            }
        }
        const double now = puglGetTime(world);
        // A slow frame never makes the owner jump ahead by more than 50 ms
        const double dtMs = std::clamp((now - last) * 1000.0, 1.0, 50.0);
        last = now;
        fit(pv);  // the window may have moved to a display of another density
        frame(static_cast<uint32_t>(dtMs));
        // A large window is several megapixels: nothing is drawn again while nothing changes
        if (!options || !options->responsive || uploaded != view->frames()) puglObscureView(pv);
        if (options && options->exitAfterMs > 0 && (now - started) * 1000.0 >= options->exitAfterMs) quit = true;
    }
};

namespace {

PuglStatus onEvent(PuglView* pv, const PuglEvent* event) {
    auto* s = static_cast<WindowState*>(puglGetHandle(pv));
    switch (event->type) {
        case PUGL_CONFIGURE:
            s->width = event->configure.width;
            s->height = event->configure.height;
            break;
        case PUGL_UNREALIZE:
            if (s->textureReady) glDeleteTextures(1, &s->texture);
            s->textureReady = false;
            break;
        case PUGL_EXPOSE:
            s->fit(pv);
            s->draw();
            break;
        case PUGL_TIMER:
            if (event->timer.id == kFrameTimer) s->tick(pv);
            break;
        case PUGL_CLOSE:
            s->quit = true;
            break;
        case PUGL_KEY_PRESS:
            if (!s->options) break;  // a plugin view leaves the keys to its host
            if (event->key.key == 's' && !s->options->screenshotPrefix.empty()) {
                const std::string path = s->options->screenshotPrefix + "-" + std::to_string(s->shots++) + ".png";
                if (desktop::writePng(path, s->view->pixels(), s->view->width(), s->view->height())) std::printf("screenshot written to %s\n", path.c_str());
            }
            break;
        case PUGL_BUTTON_PRESS:
        case PUGL_BUTTON_RELEASE:
            if (event->button.button == 0) s->pressed = event->type == PUGL_BUTTON_PRESS;
            s->pointer(event->button.x, event->button.y);
            break;
        case PUGL_SCROLL:
            if (s->options) s->scroll(event->scroll.x, event->scroll.y, event->scroll.dy * puglGetScaleFactor(pv));
            break;
        case PUGL_MOTION:
            s->pointer(event->motion.x, event->motion.y);
            break;
        default:
            break;
    }
    return PUGL_SUCCESS;
}

// OpenGL 2.1 compatibility context, double buffered and synchronised with the display
void setGlHints(PuglView* pv) {
    puglSetBackend(pv, puglGlBackend());
    puglSetViewHint(pv, PUGL_CONTEXT_API, PUGL_OPENGL_API);
    puglSetViewHint(pv, PUGL_CONTEXT_VERSION_MAJOR, 2);
    puglSetViewHint(pv, PUGL_CONTEXT_VERSION_MINOR, 1);
    puglSetViewHint(pv, PUGL_CONTEXT_PROFILE, PUGL_OPENGL_COMPATIBILITY_PROFILE);
    puglSetViewHint(pv, PUGL_DOUBLE_BUFFER, PUGL_TRUE);
    puglSetViewHint(pv, PUGL_SWAP_INTERVAL, 1);
}

}  // namespace

int runWindow(ui::UiView& view, const WindowOptions& options, const std::function<void(uint32_t)>& frame) {
    WindowState s;
    s.view = &view;
    s.options = &options;
    s.frame = frame;
    s.world = puglNewWorld(PUGL_PROGRAM, 0);
    if (!s.world) {
        std::fprintf(stderr, "cannot open the window system\n");
        return 1;
    }
    puglSetWorldString(s.world, PUGL_CLASS_NAME, "JamZero");
    PuglView* pv = puglNewView(s.world);

    // Pugl sizes are in physical pixels: the display's scale factor keeps the window the same size on a Retina screen
    const double display = std::max(1.0, puglGetWorldScaleFactor(s.world, 0, PuglPoint{0, 0}));
    const double scale = std::max(0.25, static_cast<double>(options.scale)) * display;
    const auto span = [](double v) { return static_cast<PuglSpan>(std::lround(v)); };
    puglSetViewString(pv, PUGL_WINDOW_TITLE, options.title.c_str());
    s.minWidth = view.width();
    s.minHeight = view.height();
    const double firstWidth = options.responsive ? options.width : s.minWidth, firstHeight = options.responsive ? options.height : s.minHeight;
    puglSetSizeHint(pv, PUGL_DEFAULT_SIZE, span(firstWidth * scale), span(firstHeight * scale));
    puglSetSizeHint(pv, PUGL_MIN_SIZE, span(s.minWidth * 0.5 * display), span(s.minHeight * 0.5 * display));
    setGlHints(pv);
    puglSetViewHint(pv, PUGL_RESIZABLE, PUGL_TRUE);
    puglSetViewHint(pv, PUGL_IGNORE_KEY_REPEAT, PUGL_TRUE);
    puglSetHandle(pv, &s);
    puglSetEventFunc(pv, onEvent);

    const PuglStatus st = puglRealize(pv);
    if (st != PUGL_SUCCESS) {
        std::fprintf(stderr, "cannot create the window: %s\n", puglStrerror(st));
        puglFreeView(pv);
        puglFreeWorld(s.world);
        return 1;
    }
#if defined(_WIN32)
    // Pugl gives its windows the system's icon: take the program's own (resource 1), when it has one
    const HWND window = reinterpret_cast<HWND>(puglGetNativeView(pv));
    const auto setIcon = [&](WPARAM kind, int width, int height) {
        const HANDLE icon = LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(width), GetSystemMetrics(height), LR_SHARED);
        if (icon) SendMessageW(window, WM_SETICON, kind, reinterpret_cast<LPARAM>(icon));
    };
    setIcon(ICON_BIG, SM_CXICON, SM_CYICON);
    setIcon(ICON_SMALL, SM_CXSMICON, SM_CYSMICON);
#endif
    puglShow(pv, PUGL_SHOW_RAISE);

    s.started = s.last = puglGetTime(s.world);
    frame(10);
    // Pugl has no timers on X11 without the XSync extension (not built): the loop then makes the frames itself
    const bool timer = puglStartTimer(pv, kFrameTimer, kFramePeriod) == PUGL_SUCCESS;
    while (!s.quit) {
        puglUpdate(s.world, kFramePeriod);
        if (!timer && !s.quit) s.tick(pv);
    }
    if (timer) puglStopTimer(pv, kFrameTimer);

    puglFreeView(pv);
    puglFreeWorld(s.world);
    return 0;
}

}  // namespace jamzero::desktop

namespace jamzero::desktop {

struct EmbeddedView::Impl {
    WindowState state;
    PuglView* view = nullptr;
};

#if defined(__APPLE__)
double backingScaleOf(void* nsView);  // window_mac.mm
#endif

EmbeddedView::EmbeddedView(ui::UiView& view, std::function<void(uint32_t)> frame) : impl_(std::make_unique<Impl>()) {
    impl_->state.view = &view;
    impl_->state.frame = std::move(frame);
}

EmbeddedView::~EmbeddedView() { detach(); }

bool EmbeddedView::attach(void* parent, uint32_t width, uint32_t height, std::string* error) {
    detach();
    Impl& s = *impl_;
    s.state.world = puglNewWorld(PUGL_MODULE, 0);
    if (!s.state.world) {
        if (error) *error = "cannot open the window system";
        return false;
    }
    puglSetWorldString(s.state.world, PUGL_CLASS_NAME, "JamZeroPlugin");
    s.view = puglNewView(s.state.world);
    s.state.embedded = true;
    s.state.logicalWidth = width;
    s.state.logicalHeight = height;
#if defined(__APPLE__)
    // The host speaks in points, Pugl in pixels; the host's view is often not in a window yet, so the screen decides
    s.state.scale = backingScaleOf(parent);
#endif
    puglSetParent(s.view, reinterpret_cast<PuglNativeView>(parent));
    puglSetSizeHint(s.view, PUGL_DEFAULT_SIZE, static_cast<PuglSpan>(std::lround(width * s.state.scale)),
                    static_cast<PuglSpan>(std::lround(height * s.state.scale)));
    setGlHints(s.view);
    puglSetViewHint(s.view, PUGL_RESIZABLE, PUGL_TRUE);
    puglSetHandle(s.view, &s.state);
    puglSetEventFunc(s.view, onEvent);
    const PuglStatus st = puglRealize(s.view);
    if (st != PUGL_SUCCESS) {
        if (error) *error = std::string("cannot create the plugin view: ") + puglStrerror(st);
        puglFreeView(s.view);
        puglFreeWorld(s.state.world);
        s.view = nullptr;
        s.state.world = nullptr;
        return false;
    }
    puglShow(s.view, PUGL_SHOW_PASSIVE);
    s.state.started = s.state.last = puglGetTime(s.state.world);
    s.state.frame(10);
    puglStartTimer(s.view, kFrameTimer, kFramePeriod);
    return true;
}

void EmbeddedView::setSize(uint32_t width, uint32_t height) {
    Impl& s = *impl_;
    s.state.logicalWidth = width;
    s.state.logicalHeight = height;
    if (!s.view) return;
    puglSetSizeHint(s.view, PUGL_CURRENT_SIZE, static_cast<PuglSpan>(std::lround(width * s.state.scale)),
                    static_cast<PuglSpan>(std::lround(height * s.state.scale)));
}

void EmbeddedView::setVisible(bool visible) {
    Impl& s = *impl_;
    if (!s.view) return;
    if (visible) puglShow(s.view, PUGL_SHOW_PASSIVE);
    else puglHide(s.view);
}

void EmbeddedView::idle() {
    if (impl_->state.world) puglUpdate(impl_->state.world, 0.0);
}

void EmbeddedView::detach() {
    Impl& s = *impl_;
    if (!s.view) return;
    puglStopTimer(s.view, kFrameTimer);
    puglFreeView(s.view);
    puglFreeWorld(s.state.world);
    s.view = nullptr;
    s.state.world = nullptr;
}

}  // namespace jamzero::desktop
