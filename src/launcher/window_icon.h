#pragma once

struct SDL_Window;

namespace lapifors {

// Gives a window Lapifors' rabbit icon (the taskbar or Dock icon where the
// system takes it from the window).
void set_window_icon(SDL_Window* window);

// Gives the game's window Prisoner of Azkaban's own icon (on macOS this is
// the Dock icon while the game runs), so it is told apart from the launcher.
void set_game_window_icon(SDL_Window* window);

}  // namespace lapifors
