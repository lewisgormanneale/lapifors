#pragma once

// What drawing particles takes, shared by `lapifors run` (GPU) and `lapifors
// vm --world-shot` (CPU).

#include <optional>
#include <string>

#include "render/types.h"
#include "scene/actor_mesh.h"
#include "scene/static_mesh_parts.h"
#include "unreal/package_set.h"
#include "vm/particles.h"

namespace lapifors {

// An emitter's texture, decoded. Additive and modulated styles ignore the
// texture's alpha, as Unreal's do.
inline std::optional<scene::ActorMaterial> particle_texture(unreal::PackageSet& set, const vm::ParticleDraw& d,
                                                            std::string& error) {
    if (!d.texture || !d.texture->source) {
        error = "no texture";
        return std::nullopt;
    }
    auto m = scene::load_actor_material(set, d.texture->source, 0, error);
    if (m && (d.blend == render::Blend::Additive || d.blend == render::Blend::Modulated ||
              d.blend == render::Blend::Darken))
        for (std::size_t i = 3; i < m->image.rgba.size(); i += 4) m->image.rgba[i] = 255;
    return m;
}

// Where a mesh emitter's particle puts its mesh: its size scales the mesh
// (with the emitter's DrawScale), its rotation turns it.
inline render::Mat4 mesh_particle_transform(const vm::ParticleDraw& d, const vm::ParticleSprite& p) {
    return render::unreal_transform(p.location, p.rotation,
                                    {p.size[0] * d.draw_scale, p.size[1] * d.draw_scale, p.size[2] * d.draw_scale});
}

}  // namespace lapifors
