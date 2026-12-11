#include "unreal/material.h"

#include <algorithm>
#include <cmath>

#include "platform/text.h"
#include "unreal/fire_texture.h"
#include "unreal/properties.h"
#include "unreal/texture.h"

namespace lapifors::unreal {

namespace {

// FinalBlend's FrameBufferBlending values.
constexpr std::uint8_t kFbOverwrite = 0, kFbModulate = 1, kFbAlphaBlend = 2, kFbAlphaModulate = 3;
constexpr std::uint8_t kFbTranslucent = 4, kFbDarken = 5, kFbBrighten = 6;

}  // namespace

std::optional<ResolvedMaterial> resolve_material(PackageSet& set, const Package& pkg, ObjectRef ref,
                                                 std::string& error, int switch_index) {
    ResolvedMaterial out;
    const Package* p = &pkg;
    for (int depth = 0; depth < 16; ++depth) {
        ObjectHandle h = set.resolve(*p, ref);
        if (!h) {
            error = ref ? "cannot find material " + p->object_path(ref) : "no material";
            return std::nullopt;
        }
        p = h.pkg;
        const ExportEntry& e = p->exports()[static_cast<std::size_t>(h.ref - 1)];
        const std::string cls = p->export_class(e);
        std::vector<std::uint8_t> bytes;
        if (!p->read_export_data(e, bytes)) {
            error = "cannot read " + p->object_path(h.ref);
            return std::nullopt;
        }
        auto start = skip_object_header(e, bytes);
        std::optional<PropertyList> props;
        if (start) props = read_properties(*p, bytes, *start, error);
        if (!props) {
            error = p->object_path(h.ref) + ": " + error;
            return std::nullopt;
        }
        if (props->get_bool("TwoSided")) out.two_sided = true;
        if (iequals(cls, "Texture") || iequals(cls, "MovieTexture")) {
            out.texture = h;
            if (iequals(cls, "MovieTexture")) out.movie = props->get_string("MovieFilename");
            if (props->get_bool("bMasked") && out.blend == BlendMode::Opaque) out.blend = BlendMode::Masked;
            if (props->get_bool("bAlphaTexture") && out.blend == BlendMode::Opaque) out.blend = BlendMode::Alpha;
            return out;
        }
        // Procedural textures (UE1's fractal textures): a wet texture warps
        // its SourceTexture, so that picture stands for it; fire, wave, water
        // and ice textures keep a frame of their own pixels.
        if (iequals(cls, "WetTexture") || iequals(cls, "IceTexture")) {
            if (ObjectRef source = props->get_object(iequals(cls, "WetTexture") ? "SourceTexture" : "GlassTexture")) {
                ref = source;
                continue;
            }
        }
        if (iequals(cls, "FireTexture") || iequals(cls, "WaveTexture") || iequals(cls, "WaterTexture") ||
            iequals(cls, "WetTexture") || iequals(cls, "IceTexture") || iequals(cls, "FractalTexture")) {
            out.texture = h;
            if (props->get_bool("bMasked") && out.blend == BlendMode::Opaque) out.blend = BlendMode::Masked;
            if (props->get_bool("bAlphaTexture") && out.blend == BlendMode::Opaque) out.blend = BlendMode::Alpha;
            return out;
        }
        ObjectRef next = 0;
        if (iequals(cls, "Shader")) {
            next = props->get_object("Diffuse");
            if (const ObjectRef opacity = props->get_object("Opacity")) {
                if (out.blend == BlendMode::Opaque) out.blend = BlendMode::Masked;
                if (!out.opacity && opacity != next) {  // the same texture already carries its alpha
                    std::string ignored;
                    if (auto o = resolve_material(set, *p, opacity, ignored)) out.opacity = o->texture;
                }
            }
        } else if (iequals(cls, "Combiner")) {
            next = props->get_object("Material1");
            if (!next) next = props->get_object("Material2");
        } else if (iequals(cls, "TexPanner")) {
            // Offset = time * PanRate * PanDirection's vector, in texture widths.
            const auto dir = props->get_rotator("PanDirection");
            const float rate = props->get_float("PanRate", 0.1f);
            constexpr float kToRadians = 3.14159265f / 32768.0f;
            const float pitch = static_cast<float>(dir[0]) * kToRadians, yaw = static_cast<float>(dir[1]) * kToRadians;
            out.pan_u += rate * std::cos(pitch) * std::cos(yaw);
            out.pan_v += rate * std::cos(pitch) * std::sin(yaw);
            next = props->get_object("Material");
        } else if (iequals(cls, "MaterialSequence")) {
            // A timed run of materials, each shown or faded to over its
            // Time: drawn as it looks a while after it starts (Glacius's
            // floors fade to frost in a second, then back to fire over a
            // hundred thousand).
            constexpr float kSettled = 10.0f;
            constexpr std::uint8_t kFadeToMaterial = 1;
            const auto items = props->struct_array(*p, "SequenceItems");
            float start = 0;
            ObjectRef shown = 0;
            for (const auto& item : items) {
                const ObjectRef m = item.get_object("Material");
                const float time = item.get_float("Time");
                const bool fade = item.get_byte("Action") == kFadeToMaterial;
                if (start + time > kSettled) {
                    // Mid-item: a fade still shows mostly what came before.
                    const bool before_half = time > 0 && (kSettled - start) / time < 0.5f;
                    if (!(fade && before_half && shown)) shown = m;
                    break;
                }
                shown = m;
                start += time;
            }
            next = shown;
        } else if (iequals(cls, "MaterialSwitch")) {
            // Current is the index of the shown material; a level starts at
            // its first (MaterialTrigger resets switches when play begins).
            // Scripts step it on (Glacius turns fire to ice): see
            // material_switch_index.
            const auto materials = props->object_array("Materials");
            if (!out.material_switch) {
                out.material_switch = h;
                out.switch_count = static_cast<int>(materials.size());
                const auto current = static_cast<std::size_t>(std::max(0, switch_index));
                if (!materials.empty()) next = materials[std::min(current, materials.size() - 1)];
            } else if (!materials.empty()) {
                next = materials[0];
            }
            if (!next) next = props->get_object("Material");
        } else {
            // FinalBlend and every TexModifier wrap a single Material.
            if (iequals(cls, "FinalBlend") && out.blend == BlendMode::Opaque) {
                switch (props->get_byte("FrameBufferBlending", kFbOverwrite)) {
                    case kFbModulate: case kFbDarken: out.blend = BlendMode::Modulated; break;
                    case kFbAlphaBlend: case kFbAlphaModulate: out.blend = BlendMode::Alpha; break;
                    case kFbTranslucent: case kFbBrighten: out.blend = BlendMode::Translucent; break;
                    default:
                        if (props->get_bool("AlphaTest")) out.blend = BlendMode::Masked;
                        break;
                }
            }
            next = props->get_object("Material");
        }
        if (!next) {
            error = cls + " " + p->object_path(h.ref) + " has no texture";
            return std::nullopt;
        }
        ref = next;
    }
    error = "material chain too deep";
    return std::nullopt;
}

std::optional<RgbaImage> load_texture(PackageSet& set, ObjectHandle texture, std::string& error) {
    if (!texture) {
        error = "no texture";
        return std::nullopt;
    }
    auto tex = read_texture(*texture.pkg, texture.ref, error);
    if (!tex) return std::nullopt;
    if (tex->fire) {
        auto fire = set.fire_texture(texture);
        if (!fire) {
            error = "cannot run fire texture";
            return std::nullopt;
        }
        RgbaImage img;
        img.width = fire->width();
        img.height = fire->height();
        img.rgba = fire->rgba();
        img.masked = tex->masked;
        img.alpha = tex->alpha;
        img.fire = fire;
        return img;
    }
    const std::size_t level = first_available_mip(*tex);
    if (level >= tex->mips.size()) {
        error = "texture has no data";
        return std::nullopt;
    }
    std::optional<std::vector<std::uint8_t>> palette;
    if (tex->format == TextureFormat::P8) {
        ObjectHandle pal = set.resolve(*texture.pkg, tex->palette);
        if (!pal) {
            error = "palette not found";
            return std::nullopt;
        }
        palette = read_palette(*pal.pkg, pal.ref, error);
        if (!palette) return std::nullopt;
    }
    auto rgba = decode_rgba(*tex, level, palette ? &*palette : nullptr, error);
    if (!rgba) return std::nullopt;
    RgbaImage img;
    img.width = tex->mips[level].width;
    img.height = tex->mips[level].height;
    img.rgba = std::move(*rgba);
    img.masked = tex->masked;
    img.alpha = tex->alpha;
    return img;
}

std::optional<RgbaImage> load_texture(PackageSet& set, const ResolvedMaterial& material, std::string& error) {
    auto img = load_texture(set, material.texture, error);
    if (!img || !material.opacity || img->fire) return img;
    if (material.opacity.pkg == material.texture.pkg && material.opacity.ref == material.texture.ref) return img;
    std::string opacity_error;
    const auto mask = load_texture(set, material.opacity, opacity_error);
    if (!mask || mask->width <= 0 || mask->height <= 0) return img;
    // UE2's Shader takes its alpha from the Opacity material's alpha channel,
    // sampled at the same texture coordinates (so sizes need not match).
    for (int y = 0; y < img->height; ++y)
        for (int x = 0; x < img->width; ++x) {
            const int mx = x * mask->width / img->width, my = y * mask->height / img->height;
            img->rgba[(static_cast<std::size_t>(y) * img->width + x) * 4 + 3] =
                mask->rgba[(static_cast<std::size_t>(my) * mask->width + mx) * 4 + 3];
        }
    img->masked = true;
    return img;
}

}  // namespace lapifors::unreal
