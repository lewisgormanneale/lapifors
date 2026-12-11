#include "scene/soft_raster.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace lapifors::scene {

SoftRaster::SoftRaster(int width, int height, const std::array<std::uint8_t, 3>& clear)
    : w_(width), h_(height), rgba_(static_cast<std::size_t>(width) * height * 4), depth_(static_cast<std::size_t>(width) * height, 1e30f) {
    for (std::size_t i = 0; i < depth_.size(); ++i) {
        rgba_[i * 4] = clear[0];
        rgba_[i * 4 + 1] = clear[1];
        rgba_[i * 4 + 2] = clear[2];
        rgba_[i * 4 + 3] = 255;
    }
}

void SoftRaster::draw(std::span<const render::Vertex> vertices, std::span<const std::uint32_t> indices,
                      const unreal::RgbaImage* texture, const render::Mat4& mvp, render::Blend blend) {
    const bool blended = blend != render::Blend::Opaque && blend != render::Blend::Masked;
    if (texture && (texture->width <= 0 || texture->height <= 0)) texture = nullptr;
    constexpr float kNear = 1.0f;  // clip-space w below which a triangle is dropped
    std::vector<std::array<float, 4>> clip(vertices.size());
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const float* p = vertices[i].position;
        for (int r = 0; r < 4; ++r)
            clip[i][static_cast<std::size_t>(r)] = mvp.m[static_cast<std::size_t>(r)] * p[0] + mvp.m[static_cast<std::size_t>(4 + r)] * p[1] +
                                                   mvp.m[static_cast<std::size_t>(8 + r)] * p[2] + mvp.m[static_cast<std::size_t>(12 + r)];
    }
    const float W = static_cast<float>(w_), H = static_cast<float>(h_);
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        const std::uint32_t id[3] = {indices[t], indices[t + 1], indices[t + 2]};
        float sx[3], sy[3], iw[3];
        bool behind = false;
        for (int k = 0; k < 3; ++k) {
            if (id[k] >= clip.size()) { behind = true; break; }
            const auto& c = clip[id[k]];
            if (c[3] < kNear) { behind = true; break; }
            iw[k] = 1.0f / c[3];
            sx[k] = (c[0] * iw[k] * 0.5f + 0.5f) * W;
            sy[k] = (0.5f - c[1] * iw[k] * 0.5f) * H;
        }
        if (behind) continue;
        const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
        if (std::fabs(area) < 1e-6f) continue;
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({sx[0], sx[1], sx[2]}))));
        const int x1 = std::min(w_ - 1, static_cast<int>(std::ceil(std::max({sx[0], sx[1], sx[2]}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({sy[0], sy[1], sy[2]}))));
        const int y1 = std::min(h_ - 1, static_cast<int>(std::ceil(std::max({sy[0], sy[1], sy[2]}))));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
                const float b0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area;
                const float b1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area;
                const float b2 = 1 - b0 - b1;
                if (b0 < 0 || b1 < 0 || b2 < 0) continue;
                const float w0 = b0 * iw[0], w1 = b1 * iw[1], w2 = b2 * iw[2];
                const float z = 1.0f / (w0 + w1 + w2);
                const std::size_t at = static_cast<std::size_t>(y) * w_ + x;
                if (z >= depth_[at]) continue;
                const auto& a = vertices[id[0]];
                const auto& b = vertices[id[1]];
                const auto& c = vertices[id[2]];
                float col[4] = {255, 255, 255, 255};
                if (texture) {
                    const float u = (w0 * a.uv[0] + w1 * b.uv[0] + w2 * c.uv[0]) * z;
                    const float v = (w0 * a.uv[1] + w1 * b.uv[1] + w2 * c.uv[1]) * z;
                    const int tx = ((static_cast<int>(std::floor(u * texture->width)) % texture->width) + texture->width) % texture->width;
                    const int ty = ((static_cast<int>(std::floor(v * texture->height)) % texture->height) + texture->height) % texture->height;
                    const std::uint8_t* tp = &texture->rgba[(static_cast<std::size_t>(ty) * texture->width + tx) * 4];
                    for (int k = 0; k < 4; ++k) col[k] = tp[k];
                }
                for (int k = 0; k < 4; ++k) col[k] *= (w0 * a.colour[k] + w1 * b.colour[k] + w2 * c.colour[k]) * z / 255.0f;
                if (col[3] < (blended ? 1.0f : 127.5f)) continue;  // the world shader's alpha test
                std::uint8_t* out = &rgba_[at * 4];
                if (!blended) {
                    depth_[at] = z;
                    for (int k = 0; k < 3; ++k) out[k] = static_cast<std::uint8_t>(std::clamp(col[k], 0.0f, 255.0f));
                    continue;
                }
                const float alpha = col[3] / 255.0f;
                for (int k = 0; k < 3; ++k) {
                    const float src = col[k], dst = out[k];
                    float v = dst;
                    switch (blend) {
                        case render::Blend::Translucent: v = src + dst * (1.0f - src / 255.0f); break;
                        case render::Blend::Modulated: v = 2.0f * src * dst / 255.0f; break;
                        case render::Blend::Alpha: v = src * alpha + dst * (1.0f - alpha); break;
                        case render::Blend::Additive: v = src * alpha + dst; break;
                        case render::Blend::Darken: v = dst * (1.0f - src / 255.0f); break;
                        default: break;
                    }
                    out[k] = static_cast<std::uint8_t>(std::clamp(v, 0.0f, 255.0f));
                }
            }
    }
}

void SoftRaster::clear_depth() { std::fill(depth_.begin(), depth_.end(), 1e30f); }

}  // namespace lapifors::scene
