#pragma once

// Turns an Unreal material reference (Texture, Shader, Combiner, FinalBlend,
// TexModifiers...) into the texture to draw with, decoded to RGBA8.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package_set.h"

namespace lapifors::unreal {

// Translucent adds the colour over what is behind it; Alpha blends by the
// texture's alpha (bAlphaTexture, FinalBlend's alpha blending).
enum class BlendMode : std::uint8_t { Opaque, Masked, Translucent, Modulated, Alpha };

struct ResolvedMaterial {
    ObjectHandle texture;  // the base (diffuse) texture
    BlendMode blend = BlendMode::Opaque;
    bool two_sided = false;
    // TexPanner scrolling, in whole textures per second along U and V (the
    // scenery outside the train's windows slides past this way).
    float pan_u = 0, pan_v = 0;
    // A MovieTexture's Bink file (in the game's Movies folder): the texture
    // shows the movie, looping; its stored pixels are the still before it.
    std::string movie;
    // The first MaterialSwitch on the way, if any, and how many materials it
    // switches between: scripts step its Current (Glacius turns fire to ice).
    ObjectHandle material_switch;
    int switch_count = 0;
    // A Shader's Opacity material, when it is another texture than the
    // diffuse: its alpha is the drawn alpha (the Rictusempra crates' target
    // sign is a solid yellow picture with the chevron cut out by RictuAlpha).
    ObjectHandle opacity;
};

// Follows the material graph from `ref` in `pkg` to its diffuse texture,
// through the `switch_index`th material of a MaterialSwitch (0: the one a
// level starts with).
std::optional<ResolvedMaterial> resolve_material(PackageSet& set, const Package& pkg, ObjectRef ref,
                                                 std::string& error, int switch_index = 0);

struct RgbaImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
    bool masked = false;
    bool alpha = false;  // the texture is blended by its alpha (bAlphaTexture)
    // Set when the image is a frame of a fire texture: draw fire->rgba()
    // again whenever fire->serial() changes.
    std::shared_ptr<FireTexture> fire;
    bool opaque = false;  // alpha was set to 255 after decoding (redo it on each new frame)
};

// Decodes a texture's largest available mip, finding its palette in another
// package if it lives there.
std::optional<RgbaImage> load_texture(PackageSet& set, ObjectHandle texture, std::string& error);

// The texture a resolved material draws: its diffuse texture, with the alpha
// of its Shader's Opacity texture when it has one of its own.
std::optional<RgbaImage> load_texture(PackageSet& set, const ResolvedMaterial& material, std::string& error);

}  // namespace lapifors::unreal
