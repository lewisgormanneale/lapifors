#pragma once

#include <map>

// What drawing an actor's skeletal mesh takes from the game, shared by
// `lapifors run` (GPU) and `lapifors vm --world-shot` (CPU): where the actor
// puts the mesh, and which material each part of the mesh uses.

#include <algorithm>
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

// KW's skin tint (bUseSkinColorMod with SkinColorModifier R, G, B): 128 is
// neutral, so 32,32,255 is a frozen salamander's blue. {1,1,1} when off.
inline std::array<float, 3> actor_skin_tint(vm::Runtime& rt, vm::Object* a) {
    std::array<float, 3> tint{1, 1, 1};
    if (!rt.prop(a, "bUseSkinColorMod").as_bool() || !a->cls) return tint;
    const vm::Property* p = a->cls->find_property(vm::intern("SkinColorModifier"));
    if (!p || !p->struct_type) return tint;
    const vm::Value& c = rt.prop(a, "SkinColorModifier");
    const char* members[] = {"R", "G", "B"};
    for (std::size_t i = 0; i < 3; ++i) {
        const vm::Property* m = p->struct_type->find_property(vm::intern(members[i]));
        if (m && static_cast<std::size_t>(m->slot) < c.elems.size())
            tint[i] = std::min(2.0f, static_cast<float>(c.elems[static_cast<std::size_t>(m->slot)].as_int()) / 128.0f);
    }
    // An all-zero modifier is one never set: leave such actors as they are.
    if (tint[0] == 0 && tint[1] == 0 && tint[2] == 0) return {1, 1, 1};
    return tint;
}

inline bool neutral_tint(const std::array<float, 3>& t) { return t[0] == 1 && t[1] == 1 && t[2] == 1; }

// The vertices with their colours multiplied by a tint.
inline std::vector<render::Vertex> tinted(const std::vector<render::Vertex>& v, const std::array<float, 3>& tint) {
    std::vector<render::Vertex> out = v;
    for (render::Vertex& x : out)
        for (std::size_t i = 0; i < 3; ++i)
            x.colour[i] = static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(x.colour[i]) * tint[i]));
    return out;
}

// Whether an actor is drawn: not destroyed, not hidden, and not KW's
// bSpecialHidden ("just cut out the rendering": the actor still animates,
// as the hidden helper a climb follows does).
inline bool actor_drawn(vm::Runtime& rt, vm::Object* a) {
    return !rt.prop(a, "bDeleteMe").as_bool() && !rt.prop(a, "bHidden").as_bool() && !rt.prop(a, "bSpecialHidden").as_bool();
}

// KW's Lumos surfaces (Actor.LumosType: Lumos_Appear 1, Lumos_Disappear 2).
// While the hero's Lumos is lit (Pawn.bLumosOn, until bLumosOff asks for
// the surfaces back) the engine works out each surface's alpha from how far
// it is from the hero, within Pawn.fLumosRadius: Lumos_Disappear walls fade
// away near the light and Lumos_Appear ones show only there.
struct LumosLight {
    bool on = false;
    std::array<float, 3> centre{};
    float radius = 0;
};

inline LumosLight lumos_light(vm::Runtime& rt, vm::World& world) {
    LumosLight l;
    vm::Object* hero = world.level ? rt.prop(world.level, "PlayerHeroActor").o : nullptr;
    if (!hero || !rt.prop(hero, "bLumosOn").as_bool() || rt.prop(hero, "bLumosOff").as_bool()) return l;
    const vm::Value& loc = rt.prop(hero, "Location");
    for (std::size_t i = 0; i < 3 && i < loc.elems.size(); ++i) l.centre[i] = loc.elems[i].as_float();
    l.radius = rt.prop(hero, "fLumosRadius").as_float();
    l.on = l.radius > 0;
    return l;
}

// How much of a Lumos surface shows at a point: 1 as placed, 0 gone. Fully
// lit within half the radius, fading out to the radius's edge.
inline float lumos_visibility(int type, const LumosLight& l, const std::array<float, 3>& p) {
    float lit = 0;
    if (l.on) {
        const float dx = p[0] - l.centre[0], dy = p[1] - l.centre[1], dz = p[2] - l.centre[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float t = std::clamp((d - 0.5f * l.radius) / (0.5f * l.radius), 0.0f, 1.0f);
        lit = 1 - t * t * (3 - 2 * t);
    }
    return type == 2 ? 1 - lit : lit;
}

// A Lumos surface's vertices with their alpha scaled by how much shows at
// each, placed by `to_world`. False when none of it shows.
inline bool lumos_vertices(int type, const LumosLight& l, const render::Mat4& to_world, const std::vector<render::Vertex>& in,
                           std::vector<render::Vertex>& out) {
    out = in;
    bool any = false;
    for (render::Vertex& v : out) {
        const float f = lumos_visibility(type, l, render::transform_point(to_world, {v.position[0], v.position[1], v.position[2]}));
        v.colour[3] = static_cast<std::uint8_t>(static_cast<float>(v.colour[3]) * f + 0.5f);
        any = any || v.colour[3] > 0;
    }
    return any;
}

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

// The bone turns scripts have given an actor (SetBoneRotation), for posing.
inline std::vector<scene::BoneTurn> actor_bone_turns(vm::World& world, vm::Object* a) {
    std::vector<scene::BoneTurn> turns;
    constexpr float kRotToRad = 3.14159265358979f / 32768.0f;
    for (auto it = world.bone_turns.lower_bound({a, 0}); it != world.bone_turns.end() && it->first.first == a; ++it)
        turns.push_back({vm::name_text(it->first.second), static_cast<float>(it->second.pitch) * kRotToRad,
                         static_cast<float>(it->second.yaw) * kRotToRad, static_cast<float>(it->second.roll) * kRotToRad,
                         it->second.alpha});
    return turns;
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
    // The mesh is drawn at Location + PrePivot (world space). KW's
    // Actor.bAlignBottom (with bCollideWorld) and bAlignBottomAlways also
    // line up the bottom of the mesh's visual bounds with the bottom of the
    // collision cylinder; without them the mesh origin is the cylinder's
    // middle. Character meshes have their feet at the mesh origin, so the
    // player's characters (bAlignBottom off) set PrePivot.Z = -42 instead.
    std::array<float, 3> location = vec("Location");
    std::array<float, 3> pivot = vec("PrePivot");
    if (rt.prop(a, "bAlignBottomAlways").as_bool() ||
        (rt.prop(a, "bAlignBottom").as_bool() && rt.prop(a, "bCollideWorld").as_bool())) {
        const float bottom = rt.prop(a, "CollisionHeight").as_float() + vm::cylinder_drop(rt, a);
        pivot[2] -= bottom + mesh.bottom * scale[2];
    }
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
