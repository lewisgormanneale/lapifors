#pragma once

// Text for the launcher: TrueType fonts (built into the program) drawn with
// SDL's 2D renderer from glyph atlases baked on demand with stb_truetype.

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

namespace lapifors::launcher {

enum class FontId { Title, Body, Bold, Count };

class Text {
public:
    explicit Text(SDL_Renderer* r);
    ~Text();
    Text(const Text&) = delete;
    Text& operator=(const Text&) = delete;

    // Pixels per logical point (2 on a Retina screen); atlases are baked for it.
    void set_density(float d);

    // Draws a line of UTF-8 text with its top-left at (x, y), in points.
    // Returns the width drawn. `tracking` adds space between letters (in ems).
    float draw(FontId f, float size, float x, float y, std::string_view s, SDL_FColor color, float tracking = 0);
    float width(FontId f, float size, std::string_view s, float tracking = 0);
    float line_height(FontId f, float size);
    // Height of capital letters, for centring caps in buttons.
    float cap_height(FontId f, float size);

    // Breaks text into lines no wider than `max_w` (at spaces; "\n" forces a break).
    std::vector<std::string> wrap(FontId f, float size, std::string_view s, float max_w);
    // Shortens text with "…" to fit `max_w`.
    std::string elide(FontId f, float size, std::string_view s, float max_w);

private:
    struct Face;
    struct Atlas;
    Atlas& atlas(FontId f, float size);

    SDL_Renderer* r_;
    float density_ = 1;
    std::vector<std::unique_ptr<Face>> faces_;
    std::map<std::pair<int, int>, std::unique_ptr<Atlas>> atlases_;
};

}  // namespace lapifors::launcher
