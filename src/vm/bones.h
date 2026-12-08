#pragma once

// Posing an actor's skeleton as the engine does when drawing it, shared by
// the renderers (app/actor_draw.h) and the VM's bone natives (bones.cpp:
// GetBoneCoords, AttachToBone and the like).

#include <algorithm>
#include <array>
#include <map>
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

}  // namespace lapifors
