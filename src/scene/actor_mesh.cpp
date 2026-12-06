#include "scene/actor_mesh.h"

#include <algorithm>
#include <map>

#include "unreal/material.h"
#include "unreal/pose.h"
#include "unreal/skeletal.h"
#include "platform/text.h"

namespace lapifors::scene {

using namespace unreal;

namespace {

std::optional<ActorMesh> build(PackageSet& set, ObjectHandle handle, const SkeletalMesh* mesh,
                               std::vector<std::vector<std::uint16_t>>* part_wedges, std::string& error) {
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
            if (part_wedges) part_wedges->emplace_back();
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
            if (part_wedges) (*part_wedges)[it->second].push_back(wi);
        }
    }
    if (out.meshes.empty()) {
        error = "the mesh has no triangles";
        return std::nullopt;
    }
    return out;
}

}  // namespace

std::optional<ActorMesh> build_actor_mesh(PackageSet& set, ObjectHandle handle, std::string& error) {
    if (!handle) {
        error = "no mesh";
        return std::nullopt;
    }
    auto mesh = read_skeletal_mesh(*handle.pkg, handle.ref, error);
    if (!mesh) return std::nullopt;
    return build(set, handle, &*mesh, nullptr, error);
}

std::optional<ActorModel> build_actor_model(PackageSet& set, ObjectHandle handle, std::string& error) {
    if (!handle) {
        error = "no mesh";
        return std::nullopt;
    }
    ActorModel model;
    auto mesh = read_skeletal_mesh(*handle.pkg, handle.ref, error);
    if (!mesh) return std::nullopt;
    model.mesh = std::move(*mesh);
    auto drawable = build(set, handle, &model.mesh, &model.part_wedges, error);
    if (!drawable) return std::nullopt;
    model.drawable = std::move(*drawable);
    // The default animation: beside the mesh, or found through the set.
    if (model.mesh.animation) {
        const Package& pkg = *handle.pkg;
        ObjectHandle anim{&pkg, model.mesh.animation};
        if (model.mesh.animation < 0) {
            const ObjectRef local = pkg.find_export(pkg.object_name(model.mesh.animation), "MeshAnimation");
            anim = local > 0 ? ObjectHandle{&pkg, local} : set.resolve(pkg, model.mesh.animation);
        }
        std::string aerr;
        if (anim) model.animation = read_mesh_animation(*anim.pkg, anim.ref, aerr);
    }
    return model;
}

bool pose_actor_model(const ActorModel& model, std::string_view sequence, float frame,
                      std::vector<std::vector<render::Vertex>>& parts) {
    if (!model.animation) return false;
    const auto& seqs = model.animation->sequences;
    std::size_t index = seqs.size();
    for (std::size_t i = 0; i < seqs.size(); ++i)
        if (iequals(seqs[i].name, sequence)) index = i;
    if (index == seqs.size()) return false;
    const float frames = static_cast<float>(seqs[index].num_frames);
    std::string error;
    auto bones = animated_pose(model.mesh, *model.animation, index, std::clamp(frame, 0.0f, 1.0f) * frames, error);
    if (!bones) return false;
    const std::vector<Vec3> points = skin(model.mesh, *bones);
    parts.resize(model.drawable.meshes.size());
    for (std::size_t p = 0; p < model.drawable.meshes.size(); ++p) {
        parts[p] = model.drawable.meshes[p].vertices;
        const auto& wedges = model.part_wedges[p];
        for (std::size_t v = 0; v < parts[p].size() && v < wedges.size(); ++v) {
            const auto point = model.mesh.wedges[wedges[v]].point;
            if (point >= points.size()) continue;
            for (int c = 0; c < 3; ++c) parts[p][v].position[c] = points[point][static_cast<std::size_t>(c)];
        }
    }
    return true;
}

}  // namespace lapifors::scene
