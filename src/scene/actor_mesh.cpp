#include "scene/actor_mesh.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <map>

#include "unreal/material.h"
#include "unreal/pose.h"
#include "unreal/skeletal.h"
#include "platform/text.h"

namespace lapifors::scene {

using namespace unreal;

namespace {

// UE2's PolyFlags on a mesh material.
constexpr std::uint32_t kPfMasked = 0x2, kPfTranslucent = 0x4, kPfModulated = 0x40;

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
    {
        // Bottom-aligned: the origin still shifts the mesh across, only its
        // height is left out (Engine.dll USkeletalMeshInstance::MeshToWorld
        // 0x104e88de adds the X and Y of the turned origin, then Z only when
        // the mesh is not bottom-aligned).
        std::array<float, 3> across = render::transform_direction(rs, {-mesh->origin[0], -mesh->origin[1], -mesh->origin[2]});
        across[2] = 0;
        out.local_without_origin = render::multiply(render::unreal_transform(across, {0, 0, 0}, {1, 1, 1}), rs);
    }
    if (!points.empty()) {
        out.bottom = 1e30f;
        for (const Vec3& p : points) out.bottom = std::min(out.bottom, render::transform_point(out.local, p)[2]);
    }
    {
        const auto& b = mesh->bounds;
        out.box_bottom = 1e30f;
        for (int c = 0; c < 8; ++c) {
            const Vec3 p{b[(c & 1) ? 3 : 0], b[(c & 2) ? 4 : 1], b[(c & 4) ? 5 : 2]};
            out.box_bottom = std::min(out.box_bottom, render::transform_point(out.local, p)[2]);
        }
    }
    // The mesh's own material for each texture slot. Slots past these (or
    // empty ones) are for the actor's Skins to fill.
    std::size_t slots = mesh->textures.size();
    for (const auto& mm : mesh->materials) slots = std::max(slots, static_cast<std::size_t>(std::max(0, mm.texture)) + 1);
    out.slot_materials.resize(slots);
    for (std::size_t i = 0; i < mesh->textures.size(); ++i)
        if (mesh->textures[i]) out.slot_materials[i] = set.resolve(*handle.pkg, mesh->textures[i]);
    std::map<std::size_t, std::size_t> by_material;
    for (const auto& t : mesh->triangles) {
        auto [it, added] = by_material.emplace(t.material, out.meshes.size());
        if (added) {
            SceneMesh m;
            m.name = mesh->name + " material " + std::to_string(t.material);
            std::size_t slot = 0;
            std::uint32_t flags = 0;
            if (t.material < mesh->materials.size()) {
                slot = static_cast<std::size_t>(std::max(0, mesh->materials[t.material].texture));
                flags = mesh->materials[t.material].poly_flags;
            }
            if (slot < out.slot_materials.size() && out.slot_materials[slot]) {
                std::string merr;
                if (auto mat = load_actor_material(set, out.slot_materials[slot], flags, merr)) {
                    m.blend = mat->blend;
                    out.textures.push_back({std::move(mat->name), std::move(mat->image)});
                    m.texture = static_cast<int>(out.textures.size() - 1);
                }
            }
            out.slots.push_back(slot);
            out.poly_flags.push_back(flags);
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

std::optional<ActorMaterial> load_actor_material(PackageSet& set, ObjectHandle material, std::uint32_t poly_flags,
                                                 std::string& error) {
    if (!material) {
        error = "no material";
        return std::nullopt;
    }
    auto r = resolve_material(set, *material.pkg, material.ref, error);
    if (!r) return std::nullopt;
    auto img = load_texture(set, *r, error);
    if (!img) return std::nullopt;
    ActorMaterial out;
    out.name = r->texture.pkg->object_path(r->texture.ref);
    out.blend = r->blend;
    out.movie = r->movie;
    if (out.blend == BlendMode::Opaque) {
        if (poly_flags & kPfModulated) out.blend = BlendMode::Modulated;
        else if (poly_flags & kPfTranslucent) out.blend = BlendMode::Translucent;
        else if (poly_flags & kPfMasked) out.blend = BlendMode::Masked;
    }
    if (out.blend == BlendMode::Opaque || out.blend == BlendMode::Modulated) {
        for (std::size_t i = 3; i < img->rgba.size(); i += 4) img->rgba[i] = 255;
        img->opaque = true;
    }
    out.image = std::move(*img);
    return out;
}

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
        if (model.animation) model.bone_tracks = bone_tracks(model.mesh, *model.animation);
    }
    return model;
}

bool pose_actor_model(const ActorModel& model, std::string_view sequence, float frame,
                      std::vector<std::vector<render::Vertex>>& parts) {
    std::vector<BoneTransform> bones;
    return pose_actor_model(model, sequence, frame, parts, bones);
}

bool pose_actor_model(const ActorModel& model, std::string_view sequence, float frame,
                      std::vector<std::vector<render::Vertex>>& parts, std::vector<BoneTransform>& bones_out) {
    if (!model.animation) return false;
    const auto& seqs = model.animation->sequences;
    std::size_t index = seqs.size();
    for (std::size_t i = 0; i < seqs.size(); ++i)
        if (iequals(seqs[i].name, sequence)) index = i;
    if (index == seqs.size()) return false;
    const float frames = static_cast<float>(seqs[index].num_frames);
    std::string error;
    auto bones = animated_pose(model.mesh, *model.animation, model.bone_tracks, index, std::clamp(frame, 0.0f, 1.0f) * frames, error);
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
    bones_out = std::move(*bones);
    return true;
}

namespace {

std::optional<std::vector<BoneTransform>> sequence_pose(const ActorModel& model, std::string_view sequence, float frame) {
    if (!model.animation) return std::nullopt;
    const auto& seqs = model.animation->sequences;
    for (std::size_t i = 0; i < seqs.size(); ++i)
        if (iequals(seqs[i].name, sequence)) {
            std::string error;
            return animated_pose(model.mesh, *model.animation, model.bone_tracks, i,
                                 std::clamp(frame, 0.0f, 1.0f) * static_cast<float>(seqs[i].num_frames), error);
        }
    return std::nullopt;
}

// Bone transforms relative to their parents (the root's is its own).
std::vector<BoneTransform> to_local(const SkeletalMesh& mesh, const std::vector<BoneTransform>& world) {
    std::vector<BoneTransform> local(world.size());
    for (std::size_t i = 0; i < world.size(); ++i) {
        const auto parent = static_cast<std::size_t>(i < mesh.bones.size() ? mesh.bones[i].parent : 0);
        local[i] = i == 0 || parent >= world.size() ? world[i] : compose(inverse(world[parent]), world[i]);
    }
    return local;
}

std::vector<BoneTransform> to_world(const SkeletalMesh& mesh, const std::vector<BoneTransform>& local) {
    std::vector<BoneTransform> world(local.size());
    for (std::size_t i = 0; i < local.size(); ++i) {
        const auto parent = static_cast<std::size_t>(i < mesh.bones.size() ? mesh.bones[i].parent : 0);
        world[i] = i == 0 || parent >= i ? local[i] : compose(world[parent], local[i]);
    }
    return world;
}

BoneTransform blend(const BoneTransform& a, const BoneTransform& b, float t) {
    BoneTransform out;
    Quat q = b.rotation;
    const float dot = a.rotation[0] * q[0] + a.rotation[1] * q[1] + a.rotation[2] * q[2] + a.rotation[3] * q[3];
    if (dot < 0)
        for (auto& c : q) c = -c;
    float len = 0;
    for (std::size_t k = 0; k < 4; ++k) {
        out.rotation[k] = a.rotation[k] + (q[k] - a.rotation[k]) * t;
        len += out.rotation[k] * out.rotation[k];
    }
    len = std::sqrt(len);
    if (len > 0)
        for (auto& c : out.rotation) c /= len;
    for (std::size_t k = 0; k < 3; ++k) out.translation[k] = a.translation[k] + (b.translation[k] - a.translation[k]) * t;
    return out;
}

}  // namespace

bool pose_actor_layers(const ActorModel& model, const std::vector<AnimLayer>& layers,
                       std::vector<std::vector<render::Vertex>>& parts, std::vector<BoneTransform>& bones_out,
                       const std::vector<BoneTurn>& turns) {
    std::vector<BoneTransform> world;
    if (!pose_actor_bones(model, layers, world, turns)) return false;
    const std::vector<Vec3> points = skin(model.mesh, world);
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
    bones_out = std::move(world);
    return true;
}

bool pose_actor_bones(const ActorModel& model, const std::vector<AnimLayer>& layers, std::vector<BoneTransform>& bones_out,
                      const std::vector<BoneTurn>& turns) {
    if (layers.empty()) return false;
    bool posed = false;
    std::vector<BoneTransform> world;
    if (auto base = sequence_pose(model, layers[0].sequence, layers[0].frame)) {
        world = std::move(*base);
        posed = true;
    } else {
        world = reference_pose(model.mesh);
    }
    if (layers.size() > 1 || (posed && !turns.empty())) {
        std::vector<BoneTransform> local = to_local(model.mesh, world);
        const std::size_t n = local.size();
        for (std::size_t li = 1; li < layers.size(); ++li) {
            const AnimLayer& layer = layers[li];
            if (layer.alpha <= 0) continue;
            auto over = sequence_pose(model, layer.sequence, layer.frame);
            if (!over || over->size() != n) continue;
            const std::vector<BoneTransform> over_local = to_local(model.mesh, *over);
            // The bones the channel moves: the named bone and everything under it.
            std::vector<char> moved(n, layer.bone.empty() && !layer.changed_only ? 1 : 0);
            if (layer.changed_only) {
                auto rest = sequence_pose(model, layer.sequence, 0);
                if (!rest || rest->size() != n) continue;
                const std::vector<BoneTransform> rest_local = to_local(model.mesh, *rest);
                for (std::size_t i = 0; i < n; ++i) {
                    const BoneTransform& x = rest_local[i];
                    const BoneTransform& y = over_local[i];
                    float d = 0;
                    for (int c = 0; c < 3; ++c) d = std::max(d, std::fabs(x.translation[static_cast<std::size_t>(c)] - y.translation[static_cast<std::size_t>(c)]));
                    for (int c = 0; c < 4; ++c) d = std::max(d, std::fabs(x.rotation[static_cast<std::size_t>(c)] - y.rotation[static_cast<std::size_t>(c)]));
                    if (d > 1e-3f) moved[i] = 1;
                }
            } else if (!layer.bone.empty()) {
                const int start = find_bone(model, layer.bone);
                if (start < 0) continue;
                moved[static_cast<std::size_t>(start)] = 1;
                for (std::size_t i = 1; i < n; ++i) {
                    const auto parent = static_cast<std::size_t>(model.mesh.bones[i].parent);
                    if (parent < i && moved[parent]) moved[i] = 1;
                }
            }
            const float alpha = std::min(layer.alpha, 1.0f);
            for (std::size_t i = 0; i < n; ++i)
                if (moved[i]) local[i] = blend(local[i], over_local[i], alpha);
            posed = true;
        }
        // Script bone turns, in each bone's own space: Unreal's rotator is
        // yaw about Z, then pitch (raising X toward Z), then roll. Skeletal
        // rotations here are the conjugates of Unreal's quaternions (the
        // stored bone quaternions are), so yaw and roll turn the other way
        // (checked against the game's head look, which uses both).
        for (const BoneTurn& turn : turns) {
            const int i = find_bone(model, turn.bone);
            if (i < 0 || turn.alpha <= 0) continue;
            auto axis_turn = [](int axis, float angle) {
                BoneTransform t;
                t.rotation = {0, 0, 0, std::cos(angle * 0.5f)};
                t.rotation[static_cast<std::size_t>(axis)] = std::sin(angle * 0.5f);
                return t;
            };
            const BoneTransform r = compose(axis_turn(0, -turn.roll), compose(axis_turn(1, turn.pitch), axis_turn(2, -turn.yaw)));
            const auto bi = static_cast<std::size_t>(i);
            local[bi] = blend(local[bi], compose(local[bi], r), std::min(turn.alpha, 1.0f));
        }
        world = to_world(model.mesh, local);
    }
    if (!posed) return false;
    bones_out = std::move(world);
    return true;
}

int find_bone(const ActorModel& model, std::string_view name) {
    for (std::size_t i = 0; i < model.mesh.bones.size(); ++i)
        if (iequals(model.mesh.bones[i].name, name)) return static_cast<int>(i);
    return -1;
}

render::Mat4 bone_matrix(const BoneTransform& bone) {
    const float x = bone.rotation[0], y = bone.rotation[1], z = bone.rotation[2], w = bone.rotation[3];
    render::Mat4 m;
    // Column-major: column k is where the bone's axis k points.
    m.m = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w),     2 * (x * z - y * w),     0,
           2 * (x * y - z * w),     1 - 2 * (x * x + z * z), 2 * (y * z + x * w),     0,
           2 * (x * z + y * w),     2 * (y * z - x * w),     1 - 2 * (x * x + y * y), 0,
           bone.translation[0],     bone.translation[1],     bone.translation[2],     1};
    return m;
}

}  // namespace lapifors::scene
