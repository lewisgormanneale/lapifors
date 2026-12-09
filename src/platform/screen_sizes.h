#pragma once

// The screen sizes the player can pick, in the game's Video options and in
// the launcher alike. The game's own list (512x384 to 1280x960, all 4:3) plus
// the wide and large sizes of today's screens.

#include <array>
#include <string>

namespace lapifors {

struct ScreenSize {
    int w, h;
    std::string text() const { return std::to_string(w) + "x" + std::to_string(h); }
};

inline constexpr std::array<ScreenSize, 11> kScreenSizes{{
    {512, 384}, {640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 960},
    {1600, 900}, {1600, 1200}, {1920, 1080}, {2560, 1440}, {3840, 2160},
}};

}  // namespace lapifors
