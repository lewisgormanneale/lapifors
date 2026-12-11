#include "unreal/texture.h"

#include <algorithm>
#include <array>

#include "unreal/archive.h"
#include "unreal/properties.h"

namespace lapifors::unreal {

const char* texture_format_name(TextureFormat f) {
    switch (f) {
        case TextureFormat::P8: return "P8";
        case TextureFormat::RGBA7: return "RGBA7";
        case TextureFormat::RGB16: return "RGB16";
        case TextureFormat::DXT1: return "DXT1";
        case TextureFormat::RGB8: return "RGB8";
        case TextureFormat::RGBA8: return "RGBA8";
        case TextureFormat::NoData: return "NODATA";
        case TextureFormat::DXT3: return "DXT3";
        case TextureFormat::DXT5: return "DXT5";
        case TextureFormat::L8: return "L8";
        case TextureFormat::G16: return "G16";
        case TextureFormat::RRRGGGBBB: return "RRRGGGBBB";
    }
    return "unknown";
}

namespace {

// Classes whose objects store a Texture's mips: movie and procedural
// textures (the Fire package's) keep their pixels in the same layout.
bool is_texture_class(std::string_view c) {
    for (const char* t : {"MovieTexture", "FireTexture", "WaveTexture", "WaterTexture", "WetTexture", "IceTexture",
                          "FractalTexture", "ScriptedTexture"})
        if (c == t) return true;
    return false;
}

struct ObjectData {
    std::vector<std::uint8_t> bytes;
    std::optional<PropertyList> props;
};

std::optional<ObjectData> load_object(const Package& pkg, ObjectRef ref, std::string_view cls,
                                      std::string& error) {
    if (ref <= 0 || static_cast<std::size_t>(ref) > pkg.exports().size()) {
        error = "not an export of this package";
        return std::nullopt;
    }
    const auto& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
    // A MovieTexture is a Texture (its stored pixels follow the same layout).
    const std::string actual = pkg.export_class(e);
    if (actual != cls && !(cls == "Texture" && is_texture_class(actual))) {
        error = "object is a " + pkg.export_class(e) + ", not a " + std::string(cls);
        return std::nullopt;
    }
    ObjectData obj;
    if (!pkg.read_export_data(e, obj.bytes)) {
        error = "cannot read object data";
        return std::nullopt;
    }
    auto start = skip_object_header(e, obj.bytes);
    if (!start) {
        error = "bad object header";
        return std::nullopt;
    }
    obj.props = read_properties(pkg, obj.bytes, *start, error);
    if (!obj.props) return std::nullopt;
    return obj;
}

std::size_t mip_bytes(TextureFormat f, std::int32_t w, std::int32_t h) {
    auto uw = static_cast<std::size_t>(std::max(w, 0));
    auto uh = static_cast<std::size_t>(std::max(h, 0));
    std::size_t blocks = ((uw + 3) / 4) * ((uh + 3) / 4);
    switch (f) {
        case TextureFormat::P8:
        case TextureFormat::L8: return uw * uh;
        case TextureFormat::RGBA8: return uw * uh * 4;
        case TextureFormat::RGB8: return uw * uh * 3;
        case TextureFormat::G16:
        case TextureFormat::RGB16: return uw * uh * 2;
        case TextureFormat::DXT1: return blocks * 8;
        case TextureFormat::DXT3:
        case TextureFormat::DXT5: return blocks * 16;
        default: return 0;
    }
}

void rgb565(std::uint16_t c, std::uint8_t out[4]) {
    out[0] = static_cast<std::uint8_t>(((c >> 11) & 31) * 255 / 31);
    out[1] = static_cast<std::uint8_t>(((c >> 5) & 63) * 255 / 63);
    out[2] = static_cast<std::uint8_t>((c & 31) * 255 / 31);
    out[3] = 255;
}

// Decodes the colour part of a DXT block into 16 RGBA pixels.
void dxt_colour(const std::uint8_t* b, bool dxt1, std::uint8_t px[16][4]) {
    std::uint16_t c0 = static_cast<std::uint16_t>(b[0] | b[1] << 8);
    std::uint16_t c1 = static_cast<std::uint16_t>(b[2] | b[3] << 8);
    std::uint8_t pal[4][4];
    rgb565(c0, pal[0]);
    rgb565(c1, pal[1]);
    for (int i = 0; i < 3; ++i) {
        if (c0 > c1 || !dxt1) {
            pal[2][i] = static_cast<std::uint8_t>((2 * pal[0][i] + pal[1][i]) / 3);
            pal[3][i] = static_cast<std::uint8_t>((pal[0][i] + 2 * pal[1][i]) / 3);
        } else {
            pal[2][i] = static_cast<std::uint8_t>((pal[0][i] + pal[1][i]) / 2);
            pal[3][i] = 0;
        }
    }
    pal[2][3] = 255;
    pal[3][3] = (dxt1 && c0 <= c1) ? 0 : 255;
    std::uint32_t bits = std::uint32_t(b[4]) | std::uint32_t(b[5]) << 8 | std::uint32_t(b[6]) << 16 |
                         std::uint32_t(b[7]) << 24;
    for (int i = 0; i < 16; ++i) {
        std::copy_n(pal[(bits >> (2 * i)) & 3], 4, px[i]);
    }
}

void dxt5_alpha(const std::uint8_t* b, std::uint8_t px[16][4]) {
    std::array<std::uint8_t, 8> a{};
    a[0] = b[0];
    a[1] = b[1];
    if (a[0] > a[1]) {
        for (int i = 1; i < 7; ++i) a[1 + i] = static_cast<std::uint8_t>(((7 - i) * a[0] + i * a[1]) / 7);
    } else {
        for (int i = 1; i < 5; ++i) a[1 + i] = static_cast<std::uint8_t>(((5 - i) * a[0] + i * a[1]) / 5);
        a[6] = 0;
        a[7] = 255;
    }
    std::uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= std::uint64_t(b[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) px[i][3] = a[(bits >> (3 * i)) & 7];
}

}  // namespace

std::optional<TextureInfo> read_texture(const Package& pkg, ObjectRef ref, std::string& error) {
    auto obj = load_object(pkg, ref, "Texture", error);
    if (!obj) return std::nullopt;
    const auto& props = *obj->props;

    TextureInfo tex;
    tex.name = pkg.object_path(ref);
    tex.format = static_cast<TextureFormat>(props.get_byte("Format", 0));
    tex.width = props.get_int("USize");
    tex.height = props.get_int("VSize");
    tex.masked = props.get_bool("bMasked");
    tex.alpha = props.get_bool("bAlphaTexture");
    tex.palette = props.get_object("Palette");
    if (const Property* p = props.find("MipZero"); p && p->size == 4) {
        // Color is declared as B, G, R, A.
        const std::uint8_t* c = obj->bytes.data() + p->value_offset;
        tex.average[0] = c[2];
        tex.average[1] = c[1];
        tex.average[2] = c[0];
        tex.average[3] = c[3];
        tex.has_average = true;
    }

    MemoryByteSource src(obj->bytes);
    Archive ar(src);
    ar.seek(props.end());
    std::int32_t mip_count = ar.compact_index();
    if (!ar.ok() || mip_count < 0 || mip_count > 16) {
        error = "bad mip count";
        return std::nullopt;
    }
    for (std::int32_t i = 0; i < mip_count; ++i) {
        ar.u32();  // lazy-array skip position (absolute file offset of the mip's end)
        std::int32_t size = ar.compact_index();
        if (!ar.ok() || size < 0 || static_cast<std::uint64_t>(size) > ar.size() - ar.tell()) {
            error = "bad mip " + std::to_string(i) + " size";
            return std::nullopt;
        }
        Mipmap m;
        m.data.resize(static_cast<std::size_t>(size));
        ar.bytes(m.data.data(), m.data.size());
        m.width = ar.i32();
        m.height = ar.i32();
        ar.u8();  // UBits
        ar.u8();  // VBits
        if (!ar.ok()) {
            error = "truncated mip " + std::to_string(i);
            return std::nullopt;
        }
        tex.mips.push_back(std::move(m));
    }
    tex.cls = pkg.export_class(pkg.exports()[static_cast<std::size_t>(ref - 1)]);
    if (tex.cls == "FireTexture") {
        // UFireTexture::Serialize writes the spark array after the mips.
        FireSettings f;
        f.ubits = props.get_byte("UBits");
        f.vbits = props.get_byte("VBits");
        f.render_heat = props.get_byte("RenderHeat");
        f.old_render_heat = props.get_byte("OldRenderHeat");
        f.rising = props.get_bool("bRising");
        f.fx_frequency = props.get_byte("FX_Frequency");
        f.sparks_limit = props.get_int("SparksLimit");
        f.num_sparks = props.get_int("NumSparks");
        f.prime_count = props.get_byte("PrimeCount");
        f.prime_current = props.get_byte("PrimeCurrent");
        f.min_frame_rate = props.get_float("MinFrameRate");
        f.max_frame_rate = props.get_float("MaxFrameRate");
        f.star_status = props.get_byte("StarStatus") != 0;
        const std::int32_t count = ar.compact_index();
        if (ar.ok() && count >= 0 && count <= 0x2000) {
            for (std::int32_t i = 0; i < count; ++i) {
                std::array<std::uint8_t, 8> sp{};
                ar.bytes(sp.data(), sp.size());
                if (!ar.ok()) break;
                f.sparks.push_back(sp);
            }
        }
        tex.fire = std::move(f);
    }
    if (!tex.mips.empty() && (tex.width == 0 || tex.height == 0)) {
        tex.width = tex.mips[0].width;
        tex.height = tex.mips[0].height;
    }
    return tex;
}

std::optional<std::vector<std::uint8_t>> read_palette(const Package& pkg, ObjectRef ref,
                                                      std::string& error) {
    auto obj = load_object(pkg, ref, "Palette", error);
    if (!obj) return std::nullopt;
    MemoryByteSource src(obj->bytes);
    Archive ar(src);
    ar.seek(obj->props->end());
    std::int32_t count = ar.compact_index();
    if (!ar.ok() || count <= 0 || count > 256) {
        error = "bad palette size";
        return std::nullopt;
    }
    std::vector<std::uint8_t> colours(256 * 4, 0);
    ar.bytes(colours.data(), static_cast<std::size_t>(count) * 4);
    if (!ar.ok()) {
        error = "truncated palette";
        return std::nullopt;
    }
    return colours;
}

std::size_t first_available_mip(const TextureInfo& tex) {
    for (std::size_t i = 0; i < tex.mips.size(); ++i) {
        const auto& m = tex.mips[i];
        std::size_t need = mip_bytes(tex.format, m.width, m.height);
        if (!m.data.empty() && m.data.size() >= need) return i;
    }
    return tex.mips.size();
}

std::optional<std::vector<std::uint8_t>> decode_rgba(const TextureInfo& tex, std::size_t level,
                                                     const std::vector<std::uint8_t>* palette,
                                                     std::string& error) {
    if (level >= tex.mips.size()) {
        error = "no such mip level";
        return std::nullopt;
    }
    const Mipmap& m = tex.mips[level];
    if (m.width <= 0 || m.height <= 0 || m.width > 8192 || m.height > 8192) {
        error = "bad mip dimensions";
        return std::nullopt;
    }
    std::size_t need = mip_bytes(tex.format, m.width, m.height);
    if (need == 0) {
        error = std::string("format ") + texture_format_name(tex.format) + " is not supported yet";
        return std::nullopt;
    }
    if (m.data.size() < need) {
        error = "mip data is smaller than its size says";
        return std::nullopt;
    }
    const auto w = static_cast<std::size_t>(m.width);
    const auto h = static_cast<std::size_t>(m.height);
    std::vector<std::uint8_t> out(w * h * 4);
    const std::uint8_t* d = m.data.data();

    switch (tex.format) {
        case TextureFormat::P8: {
            if (!palette || palette->size() < 256 * 4) {
                error = "P8 texture needs a palette";
                return std::nullopt;
            }
            for (std::size_t i = 0; i < w * h; ++i) {
                std::copy_n(palette->data() + d[i] * 4, 4, &out[i * 4]);
                // A masked texture's colour 0 is see-through, and black: its
                // palette colour (often bright green) would otherwise bleed
                // into the edges when the texture is filtered or blended.
                if (tex.masked && d[i] == 0) std::fill_n(&out[i * 4], 4, std::uint8_t{0});
            }
            break;
        }
        case TextureFormat::L8:
            for (std::size_t i = 0; i < w * h; ++i) {
                out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = d[i];
                out[i * 4 + 3] = 255;
            }
            break;
        case TextureFormat::G16:
            for (std::size_t i = 0; i < w * h; ++i) {
                out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = d[i * 2 + 1];
                out[i * 4 + 3] = 255;
            }
            break;
        case TextureFormat::RGBA8:  // stored BGRA
            for (std::size_t i = 0; i < w * h; ++i) {
                out[i * 4] = d[i * 4 + 2];
                out[i * 4 + 1] = d[i * 4 + 1];
                out[i * 4 + 2] = d[i * 4];
                out[i * 4 + 3] = d[i * 4 + 3];
            }
            break;
        case TextureFormat::RGB8:  // stored BGR
            for (std::size_t i = 0; i < w * h; ++i) {
                out[i * 4] = d[i * 3 + 2];
                out[i * 4 + 1] = d[i * 3 + 1];
                out[i * 4 + 2] = d[i * 3];
                out[i * 4 + 3] = 255;
            }
            break;
        case TextureFormat::RGB16:
            for (std::size_t i = 0; i < w * h; ++i) {
                rgb565(static_cast<std::uint16_t>(d[i * 2] | d[i * 2 + 1] << 8), &out[i * 4]);
            }
            break;
        case TextureFormat::DXT1:
        case TextureFormat::DXT3:
        case TextureFormat::DXT5: {
            const bool dxt1 = tex.format == TextureFormat::DXT1;
            const std::size_t block_bytes = dxt1 ? 8 : 16;
            std::size_t bw = (w + 3) / 4, bh = (h + 3) / 4;
            for (std::size_t by = 0; by < bh; ++by) {
                for (std::size_t bx = 0; bx < bw; ++bx) {
                    const std::uint8_t* b = d + (by * bw + bx) * block_bytes;
                    std::uint8_t px[16][4];
                    dxt_colour(dxt1 ? b : b + 8, dxt1, px);
                    if (tex.format == TextureFormat::DXT3) {
                        for (int i = 0; i < 16; ++i) {
                            std::uint8_t nibble = (b[i / 2] >> ((i % 2) * 4)) & 0x0F;
                            px[i][3] = static_cast<std::uint8_t>(nibble * 17);
                        }
                    } else if (tex.format == TextureFormat::DXT5) {
                        dxt5_alpha(b, px);
                    }
                    for (std::size_t i = 0; i < 16; ++i) {
                        std::size_t x = bx * 4 + i % 4, y = by * 4 + i / 4;
                        if (x < w && y < h) std::copy_n(px[i], 4, &out[(y * w + x) * 4]);
                    }
                }
            }
            break;
        }
        default:
            error = std::string("format ") + texture_format_name(tex.format) + " is not supported yet";
            return std::nullopt;
    }
    return out;
}

}  // namespace lapifors::unreal
