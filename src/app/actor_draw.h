#pragma once

#include <map>

// What drawing an actor's skeletal mesh takes from the game, shared by
// `lapifors run` (GPU) and `lapifors vm --world-shot` (CPU): where the actor
// puts the mesh, and which material each part of the mesh uses.

#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "render/types.h"
#include "scene/actor_mesh.h"
#include "vm/names.h"
#include "vm/runtime.h"
#include "vm/world.h"

namespace lapifors {

// The animation channels playing on an actor, for posing: channel 0, then
// each higher channel with a weight above zero, in channel order. Empty when
// nothing plays on channel 0 or above.
inline std::vector<scene::AnimLayer> actor_anim_layers(vm::World& world, vm::Object* a) {
    std::vector<scene::AnimLayer> layers;
    auto base = world.anims.find(a);
    const bool have_base = base != world.anims.end() && base->second.sequence;
    layers.push_back(have_base ? scene::AnimLayer{vm::name_text(base->second.sequence), base->second.frame, 1, ""} : scene::AnimLayer{});
    for (auto it = world.channel_anims.lower_bound({a, 1}); it != world.channel_anims.end() && it->first.first == a; ++it) {
        if (!it->second.sequence) continue;
        auto b = world.channel_blends.find(it->first);
        if (b == world.channel_blends.end() || b->second.alpha <= 0) continue;
        layers.push_back({vm::name_text(it->second.sequence), it->second.frame, b->second.alpha,
                          b->second.bone ? vm::name_text(b->second.bone) : std::string()});
    }
    // Talking: the line's lip-sync curves weight the mouth shapes. Its first
    // 15 channels are speech targets; each is shown with the nearest of the
    // characters' shapes (the shapes the game's engine names).
    if (auto sp = world.speech.find(a); sp != world.speech.end()) {
        static constexpr const char* kShape[15] = {
            "AI", "AI", "AI", "AI", "AI",                                     // vowels
            "WQ", "CDGKNRSthYZ", "CDGKNRSthYZ", "FV", "CDGKNRSthYZ",
            "CDGKNRSthYZ", "MBP", "WQ", "CDGKNRSthYZ", "CDGKNRSthYZ"};
        std::map<std::string, float> weight;
        for (int c = 0; c < 15; ++c) {
            const float w = sp->second.lip->at(c, sp->second.time);
            if (w > 0.01f) weight[kShape[c]] = std::max(weight[kShape[c]], std::min(w, 1.0f));
        }
        for (const auto& [shape, w] : weight) {
            scene::AnimLayer layer{shape, 0.5f, w, ""};
            layer.changed_only = true;
            layers.push_back(std::move(layer));
        }
    }
    if (!have_base && layers.size() == 1) layers.clear();
    return layers;
}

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

// An actor attached to another's bone (AttachToBone): the bone in the
// base's mesh it rides on (None when not attached to a bone).
inline vm::Object* attachment_base(vm::Runtime& rt, vm::Object* a, vm::NameId& bone) {
    bone = static_cast<vm::NameId>(rt.prop(a, "AttachmentBone").i);
    vm::Object* base = rt.prop(a, "Base").o;
    return bone && base && base != a ? base : nullptr;
}

// Mesh space to world space for an attached actor: the base's mesh-to-world,
// then the posed bone, then the attachment's RelativeLocation/Rotation and
// its own draw scale and mesh transform.
inline render::Mat4 attached_mesh_transform(vm::Runtime& rt, vm::Object* a, const scene::ActorMesh& mesh,
                                            const render::Mat4& base_mesh_to_world, const unreal::BoneTransform& bone) {
    constexpr float kRotToRad = 3.14159265358979f / 32768.0f;
    const auto vec = [&](const char* name) {
        const vm::Value& v = rt.prop(a, name);
        std::array<float, 3> out{};
        for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
        return out;
    };
    const vm::Value& rot = rt.prop(a, "RelativeRotation");
    std::array<float, 3> rotation{};
    for (std::size_t i = 0; i < 3 && i < rot.elems.size(); ++i) rotation[i] = static_cast<float>(rot.elems[i].as_int()) * kRotToRad;
    const float draw_scale = rt.prop(a, "DrawScale").as_float();
    std::array<float, 3> scale = vec("DrawScale3D");
    if (scale == std::array<float, 3>{0, 0, 0}) scale = {1, 1, 1};
    for (auto& c : scale) c *= draw_scale;
    const render::Mat4 relative = render::unreal_transform(vec("RelativeLocation"), rotation, scale);
    // The bone's place and turn in the world, without the base's scale (bone
    // coordinates have unit axes, as UE2's GetBoneCoords gives them).
    render::Mat4 at_bone = render::multiply(base_mesh_to_world, scene::bone_matrix(bone));
    for (std::size_t c = 0; c < 3; ++c) {
        float len = 0;
        for (std::size_t r = 0; r < 3; ++r) len += at_bone.m[c * 4 + r] * at_bone.m[c * 4 + r];
        len = std::sqrt(len);
        if (len > 0)
            for (std::size_t r = 0; r < 3; ++r) at_bone.m[c * 4 + r] /= len;
    }
    return render::multiply(render::multiply(at_bone, relative), mesh.local);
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
