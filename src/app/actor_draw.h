#pragma once

// What drawing an actor's skeletal mesh takes from the game, shared by
// `lapifors run` (GPU) and `lapifors vm --world-shot` (CPU): where the actor
// puts the mesh, and which material each part of the mesh uses.

#include <array>
#include <cstddef>

#include "render/types.h"
#include "scene/actor_mesh.h"
#include "vm/runtime.h"

namespace lapifors {

// Mesh space to world space: the actor's location, rotation and draw scale,
// after the mesh's own transform.
inline render::Mat4 actor_mesh_transform(vm::Runtime& rt, vm::Object* a, const scene::ActorMesh& mesh) {
    constexpr float kRotToRad = 3.14159265358979f / 32768.0f;
    const auto vec = [&](const char* name) {
        const vm::Value& v = rt.prop(a, name);
        std::array<float, 3> out{};
        for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
        return out;
    };
    const vm::Value& rot = rt.prop(a, "Rotation");
    std::array<float, 3> rotation{};
    for (std::size_t i = 0; i < 3 && i < rot.elems.size(); ++i) rotation[i] = static_cast<float>(rot.elems[i].as_int()) * kRotToRad;
    const float draw_scale = rt.prop(a, "DrawScale").as_float();
    std::array<float, 3> scale = vec("DrawScale3D");
    if (scale == std::array<float, 3>{0, 0, 0}) scale = {1, 1, 1};
    for (auto& c : scale) c *= draw_scale;
    // The mesh is drawn at Location + PrePivot (world space). Character
    // meshes have their feet at the mesh origin while a pawn's Location is
    // the middle of its collision cylinder, so the game gives the player's
    // characters PrePivot.Z = -42 for a CollisionHeight of 38; pawns that set
    // no PrePivot are drawn with their feet at the bottom of the cylinder.
    std::array<float, 3> location = vec("Location");
    std::array<float, 3> pivot = vec("PrePivot");
    static vm::Class* pawn = rt.find_class("Engine", "Pawn");
    if (pivot == std::array<float, 3>{0, 0, 0} && pawn && a->is_a(pawn)) pivot[2] = -rt.prop(a, "CollisionHeight").as_float();
    for (std::size_t i = 0; i < 3; ++i) location[i] += pivot[i];
    return render::multiply(render::unreal_transform(location, rotation, scale), mesh.local);
}

// The material for one part: the actor's Skins entry for the part's texture
// slot when it has one (as UE2's GetSkin does), else the mesh's own. A slot
// with neither takes slot 0's material: some meshes (Hermione's main hair)
// name a slot past their textures and are drawn with the first one.
inline unreal::ObjectHandle actor_slot_material(vm::Runtime& rt, vm::Object* a, const scene::ActorMesh& mesh, std::size_t slot) {
    const vm::Value& skins = rt.prop(a, "Skins");
    if (slot < skins.elems.size() && skins.elems[slot].o && skins.elems[slot].o->source) return skins.elems[slot].o->source;
    return slot < mesh.slot_materials.size() ? mesh.slot_materials[slot] : unreal::ObjectHandle{};
}

inline unreal::ObjectHandle actor_part_material(vm::Runtime& rt, vm::Object* a, const scene::ActorMesh& mesh, std::size_t part) {
    const std::size_t slot = part < mesh.slots.size() ? mesh.slots[part] : 0;
    if (auto m = actor_slot_material(rt, a, mesh, slot)) return m;
    return actor_slot_material(rt, a, mesh, 0);
}

}  // namespace lapifors
