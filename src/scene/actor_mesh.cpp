#include "scene/actor_mesh.h"

#include <map>

#include "unreal/material.h"
#include "unreal/pose.h"
#include "unreal/skeletal.h"

namespace lapifors::scene {

using namespace unreal;

std::optional<ActorMesh> build_actor_mesh(PackageSet& set, ObjectHandle handle, std::string& error) {
    if (!handle) {
        error = "no mesh";
        return std::nullopt;
    }
    auto mesh = read_skeletal_mesh(*handle.pkg, handle.ref, error);
    if (!mesh) return std::nullopt;
    const std::vector<Vec3> points = skin(*mesh, reference_pose(*mesh));
    ActorMesh out;
    constexpr float kRotToRad = 3.14159265358979f / 32768.0f;
    // Unreal applies a mesh's scale, then its rotation, then moves it by
    // -origin (in the scaled, rotated space): local = R * S * (p - origin).
    const render::Mat4 rs = render::unreal_transform(
        {0, 0, 0},
        {mesh->rotation_origin[0] * kRotToRad, mesh->rotation_origin[1] * kRotToRad, mesh->rotation_origin[2] * kRotToRad},
        mesh->scale);
    const render::Mat4 shift = render::unreal_transform({-mesh->origin[0], -mesh->origin[1], -mesh->origin[2]}, {0, 0, 0}, {1, 1, 1});
    out.local = render::multiply(rs, shift);
    std::map<std::size_t, std::size_t> by_material;
    for (const auto& t : mesh->triangles) {
        auto [it, added] = by_material.emplace(t.material, out.meshes.size());
        if (added) {
            SceneMesh m;
            m.name = mesh->name + " material " + std::to_string(t.material);
            if (t.material < mesh->materials.size()) {
                const std::int32_t tex = mesh->materials[t.material].texture;
                if (tex >= 0 && static_cast<std::size_t>(tex) < mesh->textures.size() && mesh->textures[static_cast<std::size_t>(tex)]) {
                    std::string merr;
                    if (auto r = resolve_material(set, *handle.pkg, mesh->textures[static_cast<std::size_t>(tex)], merr)) {
                        if (auto img = load_texture(set, r->texture, merr)) {
                            m.blend = r->blend;
                            out.textures.push_back({r->texture.pkg->object_path(r->texture.ref), std::move(*img)});
                            m.texture = static_cast<int>(out.textures.size() - 1);
                        }
                    }
                }
            }
            out.meshes.push_back(std::move(m));
        }
        SceneMesh& m = out.meshes[it->second];
        for (int k = 0; k < 3; ++k) {
            const auto wi = t.wedges[static_cast<std::size_t>(k)];
            if (wi >= mesh->wedges.size()) continue;
            const auto& w = mesh->wedges[wi];
            if (w.point >= points.size()) continue;
            render::Vertex v{};
            for (int c = 0; c < 3; ++c) v.position[c] = points[w.point][static_cast<std::size_t>(c)];
            v.uv[0] = w.uv[0];
            v.uv[1] = w.uv[1];
            v.colour[0] = v.colour[1] = v.colour[2] = v.colour[3] = 255;
            m.indices.push_back(static_cast<std::uint32_t>(m.vertices.size()));
            m.vertices.push_back(v);
        }
    }
    if (out.meshes.empty()) {
        error = "the mesh has no triangles";
        return std::nullopt;
    }
    return out;
}

}  // namespace lapifors::scene
