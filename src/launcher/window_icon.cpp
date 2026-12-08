#include "launcher/window_icon.h"

#include <SDL3/SDL.h>

#include "launcher/art.h"

namespace lapifors {

namespace {

void apply(SDL_Window* window, const art::Image& icon) {
    SDL_Surface* s = SDL_CreateSurfaceFrom(icon.w, icon.h, SDL_PIXELFORMAT_RGBA32, const_cast<std::uint8_t*>(icon.rgba.data()),
                                           icon.w * 4);
    if (!s) return;
    SDL_SetWindowIcon(window, s);
    SDL_DestroySurface(s);
}

}  // namespace

void set_window_icon(SDL_Window* window) {
    if (!window) return;
    static const art::Image icon = art::rabbit_icon(128);
    apply(window, icon);
}

void set_game_window_icon(SDL_Window* window) {
    if (!window) return;
    // Big enough for the Dock on a Retina screen.
    static const art::Image icon = art::game_icon(art::Scene::Azkaban, 256);
    apply(window, icon);
}

}  // namespace lapifors
