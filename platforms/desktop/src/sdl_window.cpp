#include "audionode/desktop/sdl_window.hpp"

#include <SDL.h>

#include <algorithm>
#include <cstdio>

#include "audionode/desktop/png_io.hpp"

namespace audionode::desktop {

int runSdlWindow(ui::UiView& view, const SdlWindowOptions& options, const std::function<void(uint32_t)>& frame) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    const int w = static_cast<int>(view.width()), h = static_cast<int>(view.height());
    SDL_Window* window = SDL_CreateWindow(options.title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          static_cast<int>(static_cast<float>(w) * options.scale), static_cast<int>(static_cast<float>(h) * options.scale), 0);
    SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : nullptr;
    SDL_Texture* texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h) : nullptr;
    if (!texture) {
        std::fprintf(stderr, "cannot create the window: %s\n", SDL_GetError());
        if (renderer) SDL_DestroyRenderer(renderer);
        if (window) SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    SDL_RenderSetLogicalSize(renderer, w, h);

    bool running = true;
    bool pressed = false;
    int shots = 0;
    uint32_t last = SDL_GetTicks();
    const uint32_t started = last;
    frame(10);
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;
            if (e.type == SDL_KEYDOWN) {
                if (e.key.keysym.sym == SDLK_ESCAPE) running = false;
                if (e.key.keysym.sym == SDLK_s) {
                    const std::string path = options.screenshotPrefix + "-" + std::to_string(shots++) + ".png";
                    if (desktop::writePng(path, view.pixels(), view.width(), view.height())) std::printf("screenshot written to %s\n", path.c_str());
                }
            }
            if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEMOTION) {
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) pressed = true;
                if (e.type == SDL_MOUSEBUTTONUP && e.button.button == SDL_BUTTON_LEFT) pressed = false;
                const int wx = e.type == SDL_MOUSEMOTION ? e.motion.x : e.button.x;
                const int wy = e.type == SDL_MOUSEMOTION ? e.motion.y : e.button.y;
                float lx = 0, ly = 0;
                SDL_RenderWindowToLogical(renderer, wx, wy, &lx, &ly);
                view.setPointer(static_cast<int>(lx), static_cast<int>(ly), pressed);
            }
        }
        // A slow frame never makes the owner jump ahead by more than 50 ms
        const uint32_t now = SDL_GetTicks();
        const uint32_t dt = std::min<uint32_t>(std::max<uint32_t>(now - last, 1), 50);
        last = now;
        frame(dt);
        SDL_UpdateTexture(texture, nullptr, view.pixels(), w * 4);
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer, texture, nullptr, nullptr);
        SDL_RenderPresent(renderer);
        if (options.exitAfterMs > 0 && now - started >= options.exitAfterMs) running = false;
    }
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}

}  // namespace audionode::desktop
