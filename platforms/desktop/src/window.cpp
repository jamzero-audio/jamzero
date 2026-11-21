#include "audionode/desktop/window.hpp"

#include <pugl/gl.h>
#include <pugl/pugl.h>

#if defined(__APPLE__)
#include <OpenGL/gl.h>
#elif defined(_WIN32)
#include <windows.h>
#include <GL/gl.h>
#else
#include <GL/gl.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "audionode/desktop/png_io.hpp"

// OpenGL 1.2 names that the Windows 1.1 headers lack
#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace audionode::desktop {

namespace {

constexpr uintptr_t kFrameTimer = 1;
constexpr double kFramePeriod = 1.0 / 60.0;

// State of the window loop, reached from Pugl's event callback
struct WindowState {
    ui::UiView* view = nullptr;
    const WindowOptions* options = nullptr;
    const std::function<void(uint32_t)>* frame = nullptr;
    PuglWorld* world = nullptr;
    GLuint texture = 0;
    bool textureReady = false;
    bool quit = false;
    bool pressed = false;
    int shots = 0;
    double width = 0, height = 0;  // view size in pixels
    double last = 0, started = 0;

    // Where the panel is drawn inside the view: the largest rectangle with the panel's aspect ratio, centred
    void panelRect(double& x, double& y, double& w, double& h) const {
        const double pw = view->width(), ph = view->height();
        const double s = std::min(width / pw, height / ph);
        w = pw * s;
        h = ph * s;
        x = (width - w) * 0.5;
        y = (height - h) * 0.5;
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

    void draw() {
        const GLsizei pw = static_cast<GLsizei>(view->width()), ph = static_cast<GLsizei>(view->height());
        if (!textureReady) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pw, ph, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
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
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pw, ph, GL_BGRA, GL_UNSIGNED_BYTE, view->pixels());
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
        const double now = puglGetTime(world);
        // A slow frame never makes the owner jump ahead by more than 50 ms
        const double dtMs = std::clamp((now - last) * 1000.0, 1.0, 50.0);
        last = now;
        (*frame)(static_cast<uint32_t>(dtMs));
        puglObscureView(pv);
        if (options->exitAfterMs > 0 && (now - started) * 1000.0 >= options->exitAfterMs) quit = true;
    }
};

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
            s->draw();
            break;
        case PUGL_TIMER:
            if (event->timer.id == kFrameTimer) s->tick(pv);
            break;
        case PUGL_CLOSE:
            s->quit = true;
            break;
        case PUGL_KEY_PRESS:
            if (event->key.key == PUGL_KEY_ESCAPE) s->quit = true;
            if (event->key.key == 's') {
                const std::string path = s->options->screenshotPrefix + "-" + std::to_string(s->shots++) + ".png";
                if (desktop::writePng(path, s->view->pixels(), s->view->width(), s->view->height())) std::printf("screenshot written to %s\n", path.c_str());
            }
            break;
        case PUGL_BUTTON_PRESS:
        case PUGL_BUTTON_RELEASE:
            if (event->button.button == 0) s->pressed = event->type == PUGL_BUTTON_PRESS;
            s->pointer(event->button.x, event->button.y);
            break;
        case PUGL_MOTION:
            s->pointer(event->motion.x, event->motion.y);
            break;
        default:
            break;
    }
    return PUGL_SUCCESS;
}

}  // namespace

int runWindow(ui::UiView& view, const WindowOptions& options, const std::function<void(uint32_t)>& frame) {
    WindowState s;
    s.view = &view;
    s.options = &options;
    s.frame = &frame;
    s.world = puglNewWorld(PUGL_PROGRAM, 0);
    if (!s.world) {
        std::fprintf(stderr, "cannot open the window system\n");
        return 1;
    }
    puglSetWorldString(s.world, PUGL_CLASS_NAME, "AudioNode");
    PuglView* pv = puglNewView(s.world);

    // Pugl sizes are in physical pixels: the display's scale factor keeps the window the same size on a Retina screen
    const double display = std::max(1.0, puglGetWorldScaleFactor(s.world, 0, PuglPoint{0, 0}));
    const double scale = std::max(0.25, static_cast<double>(options.scale)) * display;
    const auto span = [](double v) { return static_cast<PuglSpan>(std::lround(v)); };
    puglSetViewString(pv, PUGL_WINDOW_TITLE, options.title.c_str());
    puglSetSizeHint(pv, PUGL_DEFAULT_SIZE, span(view.width() * scale), span(view.height() * scale));
    puglSetSizeHint(pv, PUGL_MIN_SIZE, span(view.width() * 0.5 * display), span(view.height() * 0.5 * display));
    puglSetBackend(pv, puglGlBackend());
    puglSetViewHint(pv, PUGL_CONTEXT_API, PUGL_OPENGL_API);
    puglSetViewHint(pv, PUGL_CONTEXT_VERSION_MAJOR, 2);
    puglSetViewHint(pv, PUGL_CONTEXT_VERSION_MINOR, 1);
    puglSetViewHint(pv, PUGL_CONTEXT_PROFILE, PUGL_OPENGL_COMPATIBILITY_PROFILE);
    puglSetViewHint(pv, PUGL_DOUBLE_BUFFER, PUGL_TRUE);
    puglSetViewHint(pv, PUGL_SWAP_INTERVAL, 1);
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
    puglShow(pv, PUGL_SHOW_RAISE);

    s.started = s.last = puglGetTime(s.world);
    frame(10);
    puglStartTimer(pv, kFrameTimer, kFramePeriod);
    while (!s.quit) puglUpdate(s.world, kFramePeriod);
    puglStopTimer(pv, kFrameTimer);

    puglFreeView(pv);
    puglFreeWorld(s.world);
    return 0;
}

}  // namespace audionode::desktop
