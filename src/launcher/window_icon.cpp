#include "launcher/window_icon.h"

#include <SDL3/SDL.h>

#include "launcher/art.h"

namespace lapifors {

void set_window_icon(SDL_Window* window) {
    if (!window) return;
    static const art::Image icon = art::rabbit_icon(128);
    SDL_Surface* s = SDL_CreateSurfaceFrom(icon.w, icon.h, SDL_PIXELFORMAT_RGBA32, const_cast<std::uint8_t*>(icon.rgba.data()),
                                           icon.w * 4);
    if (!s) return;
    SDL_SetWindowIcon(window, s);
    SDL_DestroySurface(s);
}

}  // namespace lapifors
