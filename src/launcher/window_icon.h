#pragma once

struct SDL_Window;

namespace lapifors {

// Gives a window Lapifors' rabbit icon (the taskbar or Dock icon where the
// system takes it from the window).
void set_window_icon(SDL_Window* window);

}  // namespace lapifors
