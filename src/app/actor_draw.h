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
#include "vm/bones.h"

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
