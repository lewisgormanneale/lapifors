#include "vm/raster.h"

#include <algorithm>
#include <cmath>

namespace lapifors::vm {

const unreal::RgbaImage* SoftwareCanvas::image(Object* material) {
    if (!material) return nullptr;
    auto it = images_.find(material);
    if (it == images_.end()) {
        std::optional<unreal::RgbaImage> img;
        if (material->source) {
            std::string error;
            if (auto m = unreal::resolve_material(rt_.packages(), *material->source.pkg, material->source.ref, error))
                img = unreal::load_texture(rt_.packages(), m->texture, error);
            if (!img && rt_.log) rt_.log("canvas texture " + name_text(material->name) + ": " + error);
        }
        it = images_.emplace(material, std::move(img)).first;
    }
    return it->second ? &*it->second : nullptr;
}

std::vector<std::uint8_t> SoftwareCanvas::draw(const DrawList& list, Rgba clear) {
    const int W = list.width, H = list.height;
    std::vector<std::uint8_t> px(static_cast<std::size_t>(W) * static_cast<std::size_t>(H) * 4);
    for (std::size_t i = 0; i < px.size(); i += 4) px[i] = clear.r, px[i + 1] = clear.g, px[i + 2] = clear.b, px[i + 3] = clear.a;
    for (const DrawItem& it : list.items) {
        const unreal::RgbaImage* img = it.image ? it.image : image(it.material);
        // Texture size in texels, as the scripts saw it (USize/VSize) vs the decoded mip.
        auto [tw, th] = it.image ? std::array<float, 2>{static_cast<float>(img->width), static_cast<float>(img->height)}
                        : rt_.canvas ? rt_.canvas->texture_size(it.material)
                                     : std::array<float, 2>{0, 0};
        const int x0 = std::max(0, static_cast<int>(std::floor(it.x))), y0 = std::max(0, static_cast<int>(std::floor(it.y)));
        const int x1 = std::min(W, static_cast<int>(std::ceil(it.x + it.w))), y1 = std::min(H, static_cast<int>(std::ceil(it.y + it.h)));
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                float r = 1, g = 1, b = 1, a = 1;
                if (img && img->width > 0 && img->height > 0) {
                    const float fu = it.u + (static_cast<float>(x) + 0.5f - it.x) / it.w * it.ul;
                    const float fv = it.v + (static_cast<float>(y) + 0.5f - it.y) / it.h * it.vl;
                    const float su = tw > 0 ? static_cast<float>(img->width) / tw : 1, sv = th > 0 ? static_cast<float>(img->height) / th : 1;
                    int tx = static_cast<int>(std::floor(fu * su)) % img->width, ty = static_cast<int>(std::floor(fv * sv)) % img->height;
                    if (tx < 0) tx += img->width;
                    if (ty < 0) ty += img->height;
                    const std::uint8_t* t = &img->rgba[(static_cast<std::size_t>(ty) * static_cast<std::size_t>(img->width) + static_cast<std::size_t>(tx)) * 4];
                    r = t[0] / 255.0f, g = t[1] / 255.0f, b = t[2] / 255.0f, a = t[3] / 255.0f;
                }
                r *= it.color[0] / 255.0f, g *= it.color[1] / 255.0f, b *= it.color[2] / 255.0f;
                std::uint8_t* d = &px[(static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(x)) * 4];
                float dr = d[0] / 255.0f, dg = d[1] / 255.0f, db = d[2] / 255.0f;
                switch (it.style) {
                    case kStyleTranslucent:  // src + dst * (1 - src)
                        dr = r + dr * (1 - r), dg = g + dg * (1 - g), db = b + db * (1 - b);
                        break;
                    case kStyleModulated:
                        dr = std::min(1.0f, dr * r * 2), dg = std::min(1.0f, dg * g * 2), db = std::min(1.0f, db * b * 2);
                        break;
                    case kStyleAdditive:
                        dr = std::min(1.0f, dr + r * a), dg = std::min(1.0f, dg + g * a), db = std::min(1.0f, db + b * a);
                        break;
                    case kStyleAlpha: case kStyleAlphaZ: case kStyleParticle: {
                        const float al = a * it.color[3] / 255.0f;
                        dr = r * al + dr * (1 - al), dg = g * al + dg * (1 - al), db = b * al + db * (1 - al);
                        break;
                    }
                    case kStyleMasked: case kStyleNormal: default:
                        if (it.style != kStyleMasked && img && img->alpha) {  // an alpha texture blends even when drawn plainly
                            const float al = a * it.color[3] / 255.0f;
                            dr = r * al + dr * (1 - al), dg = g * al + dg * (1 - al), db = b * al + db * (1 - al);
                            break;
                        }
                        if (img && img->masked && a < 0.5f) continue;
                        if (it.style == kStyleMasked && a < 0.5f) continue;
                        dr = r, dg = g, db = b;
                        break;
                }
                d[0] = static_cast<std::uint8_t>(std::clamp(dr, 0.0f, 1.0f) * 255 + 0.5f);
                d[1] = static_cast<std::uint8_t>(std::clamp(dg, 0.0f, 1.0f) * 255 + 0.5f);
                d[2] = static_cast<std::uint8_t>(std::clamp(db, 0.0f, 1.0f) * 255 + 0.5f);
            }
        }
    }
    return px;
}

}  // namespace lapifors::vm
