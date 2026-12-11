#pragma once

// The launcher's artwork, painted in code: the rabbit emblem (the app icon)
// and a backdrop for each game. Nothing here comes from the game: Lapifors'
// own art, so the repository keeps no image files at all.

#include <cstdint>
#include <vector>

namespace lapifors::art {

struct Image {
    int w = 0, h = 0;
    std::vector<std::uint8_t> rgba;  // 8-bit RGBA, top row first, not premultiplied
};

// The rabbit emblem. With `app_tile` it sits on a rounded square, as an app
// icon; without, the emblem alone on a transparent background.
Image rabbit_icon(int size, bool app_tile = true);

enum class Scene {
    Azkaban,   // a full moon over the moors
    Stone,     // the Philosopher's Stone, glowing, at dusk
    Chamber,   // the sword of Gryffindor in a flooded stone chamber
};

// A game's own app icon: its backdrop's subject on a rounded tile
// (the Dock or taskbar icon while that game runs).
Image game_icon(Scene scene, int size);

// A wide painted backdrop (the launcher's hero art). Seeded, so it is the same each time.
Image backdrop(Scene scene, int w, int h);

}  // namespace lapifors::art
