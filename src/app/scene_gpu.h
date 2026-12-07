#pragma once

// Puts a level scene on the GPU and queues its draws: shared by `lapifors fly`
// and `lapifors run`.

#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

#include "render/renderer.h"
#include "scene/level_scene.h"

namespace lapifors {

struct UploadedScene {
    std::vector<render::MeshId> meshes;
    std::vector<render::TextureId> textures;
    std::vector<std::pair<int, int>> pan_shift;  // by texture: texels it is scrolled by now
    std::vector<std::uint8_t> pan_pixels;       // scratch for scrolling
};

inline UploadedScene upload_scene(render::Renderer& r, const scene::Scene& s) {
    UploadedScene u;
    for (const auto& t : s.textures) u.textures.push_back(r.add_texture(t.image.rgba, t.image.width, t.image.height));
    for (const auto& m : s.meshes) u.meshes.push_back(r.add_mesh(m.vertices, m.indices));
    return u;
}

// Scrolls the panning textures (TexPanner) to where they are `seconds` into
// the level. The pixels are moved, by whole texels, rather than the texture
// coordinates, so the same shaders draw them.
inline void pan_scene_textures(render::Renderer& r, const scene::Scene& s, UploadedScene& u, double seconds) {
    u.pan_shift.resize(s.textures.size(), {0, 0});
    for (std::size_t i = 0; i < s.textures.size() && i < u.textures.size(); ++i) {
        const auto& t = s.textures[i];
        if (t.pan_u == 0 && t.pan_v == 0) continue;
        const int w = t.image.width, h = t.image.height;
        if (w <= 0 || h <= 0) continue;
        auto shift = [](double rate, double time, int size) {
            const double f = rate * time - std::floor(rate * time);
            return static_cast<int>(f * size) % size;
        };
        const std::pair<int, int> now{shift(t.pan_u, seconds, w), shift(t.pan_v, seconds, h)};
        if (now == u.pan_shift[i]) continue;
        u.pan_shift[i] = now;
        u.pan_pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
        for (int y = 0; y < h; ++y) {
            const int sy = (y + now.second) % h;
            for (int x = 0; x < w; ++x) {
                const int sx = (x + now.first) % w;
                const std::size_t from = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(w) + static_cast<std::size_t>(sx)) * 4;
                const std::size_t to = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4;
                for (int c = 0; c < 4; ++c) u.pan_pixels[to + static_cast<std::size_t>(c)] = t.image.rgba[from + static_cast<std::size_t>(c)];
            }
        }
        r.update_texture(u.textures[i], u.pan_pixels, w, h);
    }
}

// Fog as the zone the eye is in has it.
inline void set_scene_fog(render::Renderer& r, const scene::Scene& s, const std::array<float, 3>& eye) {
    render::Renderer::Fog fog;
    if (const scene::ZoneFog* z = scene::fog_at(s, eye)) {
        fog.enabled = true;
        fog.colour = z->colour;
        fog.start = z->start;
        fog.end = z->end;
    }
    r.set_fog(eye, fog);
}

inline void queue_scene(render::Renderer& r, const scene::Scene& s, const UploadedScene& u, bool sky = false) {
    for (const auto& d : s.draws) {
        const auto& m = s.meshes[d.mesh];
        if (m.blend == unreal::BlendMode::Modulated) continue;  // decals and shadows: not yet
        const render::TextureId tex = m.texture >= 0 ? u.textures[static_cast<std::size_t>(m.texture)] : r.white_texture();
        if (sky)
            r.draw_sky(u.meshes[d.mesh], tex, d.transform, scene::render_blend(m.blend));
        else
            r.draw(u.meshes[d.mesh], tex, d.transform, scene::render_blend(m.blend));
    }
}

// The sky zone, seen the way the eye looks (Unreal draws it behind the
// level wherever a surface is a sky backdrop).
inline void queue_sky(render::Renderer& r, const scene::Scene& s, const UploadedScene& u, const render::Mat4& projection,
                      const std::array<float, 3>& eye, float yaw, float pitch) {
    const auto sky = scene::sky_eye(s, eye);
    if (!sky) return;
    render::Renderer::Fog fog;
    if (const scene::ZoneFog* z = scene::fog_at(s, *sky)) {
        fog.enabled = true;
        fog.colour = z->colour;
        fog.start = z->start;
        fog.end = z->end;
    }
    r.set_sky(render::multiply(projection, render::unreal_view(*sky, yaw, pitch)), *sky, fog);
    queue_scene(r, s, u, true);
}

}  // namespace lapifors
