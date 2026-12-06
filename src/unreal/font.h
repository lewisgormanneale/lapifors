#pragma once

// Bitmap fonts (Engine.Font): each character is a rectangle on one of the
// font's textures.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package.h"

namespace lapifors::unreal {

struct FontCharacter {
    std::int32_t u = 0, v = 0, width = 0, height = 0;  // pixels on the texture
    std::uint8_t texture = 0;                           // index into Font::textures
};

struct Font {
    std::vector<FontCharacter> characters;  // by character code (after remapping)
    std::vector<ObjectRef> textures;        // in the font's package
    std::int32_t kerning = 0;               // extra pixels between characters
    std::map<std::uint16_t, std::uint16_t> remap;  // code -> character index, when remapped
    bool remapped = false;

    // The glyph for a Unicode code point, if the font has one.
    const FontCharacter* find(char32_t c) const;
};

std::optional<Font> read_font(const Package& pkg, ObjectRef ref, std::string& error);

}  // namespace lapifors::unreal
