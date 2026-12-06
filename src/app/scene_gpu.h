#pragma once

// Puts a level scene on the GPU and queues its draws: shared by `lapifors fly`
// and `lapifors run`.

#include <vector>

#include "render/renderer.h"
#include "scene/level_scene.h"

namespace lapifors {

struct UploadedScene {
    std::vector<render::MeshId> meshes;
    std::vector<render::TextureId> textures;
};

inline UploadedScene upload_scene(render::Renderer& r, const scene::Scene& s) {
    UploadedScene u;
    for (const auto& t : s.textures) u.textures.push_back(r.add_texture(t.image.rgba, t.image.width, t.image.height));
    for (const auto& m : s.meshes) u.meshes.push_back(r.add_mesh(m.vertices, m.indices));
    return u;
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

inline void queue_scene(render::Renderer& r, const scene::Scene& s, const UploadedScene& u) {
    // Opaque first, then everything with holes or transparency.
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& d : s.draws) {
            const auto& m = s.meshes[d.mesh];
            if (m.blend == unreal::BlendMode::Modulated) continue;  // decals and shadows: not yet
            if ((m.blend == unreal::BlendMode::Opaque) != (pass == 0)) continue;
            const render::TextureId tex = m.texture >= 0 ? u.textures[static_cast<std::size_t>(m.texture)] : r.white_texture();
            r.draw(u.meshes[d.mesh], tex, d.transform);
        }
    }
}

}  // namespace lapifors
