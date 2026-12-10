#pragma once

// Decodes Unreal Engine 2 Texture objects (and the Palettes they use) to RGBA8.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package.h"

namespace lapifors::unreal {

enum class TextureFormat : std::uint8_t {
    P8 = 0, RGBA7 = 1, RGB16 = 2, DXT1 = 3, RGB8 = 4, RGBA8 = 5, NoData = 6,
    DXT3 = 7, DXT5 = 8, L8 = 9, G16 = 10, RRRGGGBBB = 11,
};

const char* texture_format_name(TextureFormat f);

struct Mipmap {
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::vector<std::uint8_t> data;  // in the texture's own format
};

// A FireTexture's settings and its sparks (Fire package, UE1-style
// procedural texture: it stores no pixels, only what draws them).
struct FireSettings {
    std::uint8_t ubits = 0, vbits = 0;
    std::uint8_t render_heat = 0, old_render_heat = 0;
    bool rising = false;
    std::uint8_t fx_frequency = 0;
    std::int32_t sparks_limit = 0, num_sparks = 0;
    std::uint8_t prime_count = 0, prime_current = 0;
    float min_frame_rate = 0, max_frame_rate = 0;
    bool star_status = false;
    std::vector<std::array<std::uint8_t, 8>> sparks;  // Type, Heat, X, Y, ByteA..ByteD
};

struct TextureInfo {
    std::string name;  // object path within the package
    std::string cls;   // Texture, MovieTexture, FireTexture, ...
    TextureFormat format = TextureFormat::P8;
    std::int32_t width = 0;
    std::int32_t height = 0;
    bool masked = false;
    bool alpha = false;  // bAlphaTexture: blended by its alpha channel wherever it is drawn
    ObjectRef palette = 0;
    bool has_average = false;
    std::uint8_t average[4] = {};  // MipZero: the editor's average colour, as RGBA
    std::vector<Mipmap> mips;
    std::optional<FireSettings> fire;  // set for a FireTexture
};

// Reads a Texture export's properties and mip chain.
std::optional<TextureInfo> read_texture(const Package& pkg, ObjectRef ref, std::string& error);

// Reads a Palette export: 256 colours as RGBA bytes.
std::optional<std::vector<std::uint8_t>> read_palette(const Package& pkg, ObjectRef ref,
                                                      std::string& error);

// Index of the largest mip that has data. Some textures ship without their top
// mip (their NormalLOD skips it), so this is not always 0. Returns mips.size() if none.
std::size_t first_available_mip(const TextureInfo& tex);

// Converts mip `level` to tightly packed RGBA8. For P8 textures `palette` must
// hold 256 RGBA entries.
std::optional<std::vector<std::uint8_t>> decode_rgba(const TextureInfo& tex, std::size_t level,
                                                     const std::vector<std::uint8_t>* palette,
                                                     std::string& error);

}  // namespace lapifors::unreal
