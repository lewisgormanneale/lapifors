// Skeletons in the game's logic: actors' bones posed by the animation the VM
// plays on them, as the renderer poses them, for the bone natives
// (GetBoneCoords, GetBoneRotation, HasBone, GetRootLocation) and for actors
// attached to a bone (AttachToBone), which ride on it.

#include "app/actor_draw.h"
#include "scene/actor_mesh.h"
#include "vm/world.h"

#include <cmath>

#include "platform/text.h"
#include "unreal/pose.h"

namespace lapifors::vm {

namespace {

constexpr float kPi = 3.14159265358979f;

// Unit axes: bone coordinates carry no scale (as UE2's GetBoneCoords).
render::Mat4 unit_axes(render::Mat4 m) {
    for (std::size_t c = 0; c < 3; ++c) {
        float len = 0;
        for (std::size_t r = 0; r < 3; ++r) len += m.m[c * 4 + r] * m.m[c * 4 + r];
        len = std::sqrt(len);
        if (len > 0)
            for (std::size_t r = 0; r < 3; ++r) m.m[c * 4 + r] /= len;
    }
    return m;
}

}  // namespace

// A matrix's turn as a rotator (pitch, yaw, roll in Unreal units), the
// inverse of render::unreal_transform's.
std::array<int, 3> rotator_of(const render::Mat4& m) {
    const float xx = m.m[0], xy = m.m[1], xz = m.m[2];
    const float yz = m.m[6], zz = m.m[10];
    const float pitch = std::atan2(xz, std::sqrt(xx * xx + xy * xy));
    const float yaw = std::atan2(xy, xx);
    const float roll = std::atan2(-yz, zz);
    auto units = [](float r) { return static_cast<int>(std::lround(r * 32768.0f / kPi)) & 0xFFFF; };
    return {units(pitch), units(yaw), units(roll)};
}

struct World::BonePose {
    double time = -1;
    NameId sequence = 0;
    float frame = 0;
    std::shared_ptr<const scene::ActorModel> model;
    std::vector<unreal::BoneTransform> bones;  // mesh space
};

// The actor's skeleton posed as it is now (cached for the tick), or null
// when its mesh is not a skeletal mesh Lapifors can read.
const World::BonePose* World::bone_pose(Object* a) {
    Object* mesh = prop(a, "Mesh").o;
    if (!mesh || !mesh->source) return nullptr;
    auto sk = skeletons_.find(mesh);
    if (sk == skeletons_.end()) {
        std::string error;
        std::shared_ptr<const scene::ActorModel> model;
        if (auto m = scene::build_actor_model(rt.packages(), mesh->source, error); m && !m->mesh.bones.empty())
            model = std::make_shared<const scene::ActorModel>(std::move(*m));
        sk = skeletons_.emplace(mesh, std::move(model)).first;
    }
    if (!sk->second) return nullptr;
    auto& pose = bone_poses_[a];
    const Anim* base = anim(a, 0);
    const NameId seq = base ? base->sequence : 0;
    const float frame = base ? base->frame : 0;
    if (!pose || pose->model != sk->second || pose->time != rt.time || pose->sequence != seq || pose->frame != frame) {
        if (!pose) pose = std::make_shared<BonePose>();
        pose->model = sk->second;
        pose->time = rt.time;
        pose->sequence = seq;
        pose->frame = frame;
        pose->bones.clear();
        if (!scene::pose_actor_bones(*pose->model, actor_anim_layers(*this, a), pose->bones, actor_bone_turns(*this, a)))
            pose->bones = unreal::reference_pose(pose->model->mesh);
    }
    return pose.get();
}

int World::bone_index(Object* a, NameId bone) {
    const BonePose* p = bone_pose(a);
    if (!p) return -1;
    if (!bone) return p->bones.empty() ? -1 : 0;
    const int i = scene::find_bone(*p->model, name_text(bone));
    return i >= 0 && static_cast<std::size_t>(i) < p->bones.size() ? i : -1;
}

// A bone (None: the root) in the world: its origin and unit axes as columns.
bool World::bone_coords(Object* a, NameId bone, render::Mat4& out) {
    const int i = bone_index(a, bone);
    if (i < 0) return false;
    const BonePose* p = bone_pose(a);
    const render::Mat4 to_world = actor_mesh_transform(rt, a, p->model->drawable);
    out = unit_axes(render::multiply(to_world, scene::bone_matrix(p->bones[static_cast<std::size_t>(i)])));
    return true;
}

// The same as origin and X/Y/Z axes.
bool World::bone_coords(Object* a, NameId bone, unreal::Vec3& origin, unreal::Vec3 axes[3]) {
    render::Mat4 m;
    if (!bone_coords(a, bone, m)) return false;
    origin = {m.m[12], m.m[13], m.m[14]};
    for (std::size_t c = 0; c < 3; ++c) axes[c] = {m.m[c * 4], m.m[c * 4 + 1], m.m[c * 4 + 2]};
    return true;
}

// A bone's turn relative to its parent bone (Space 0) or in the world (1).
bool World::bone_rotation(Object* a, NameId bone, bool world_space, std::array<int, 3>& out) {
    render::Mat4 m;
    if (!bone_coords(a, bone, m)) return false;
    if (!world_space) {
        const BonePose* p = bone_pose(a);
        const int i = bone_index(a, bone);
        const int parent = p->model->mesh.bones[static_cast<std::size_t>(i)].parent;
        if (i > 0 && parent >= 0 && parent != i) {
            const render::Mat4 pm = unit_axes(scene::bone_matrix(p->bones[static_cast<std::size_t>(parent)]));
            const render::Mat4 bm = unit_axes(scene::bone_matrix(p->bones[static_cast<std::size_t>(i)]));
            // parent^T * bone: the bone's axes in its parent's frame.
            render::Mat4 rel;
            for (std::size_t c = 0; c < 3; ++c)
                for (std::size_t r = 0; r < 3; ++r) {
                    float d = 0;
                    for (std::size_t k = 0; k < 3; ++k) d += pm.m[r * 4 + k] * bm.m[c * 4 + k];
                    rel.m[c * 4 + r] = d;
                }
            m = rel;
        }
    }
    out = rotator_of(m);
    return true;
}

// Actors attached to a bone ride on it: the bone's place and turn, then their
// RelativeLocation and RelativeRotation (as Unreal's attachment update).
// Without a readable skeleton they are held where a hand would be: a little
// in front of the owner, at chest height.
void World::place_bone_attachments() {
    constexpr float kForward = 20.0f, kUp = 15.0f, kRotToRad = kPi / 32768.0f;
    for (auto it = bone_attachments.begin(); it != bone_attachments.end();) {
        Object* item = it->first;
        Object* owner = it->second;
        // A thing that flies off (a charged spell launched from the wand) or is
        // rebased is no longer held.
        const int physics = prop(item, "Physics").as_int();
        if (prop(item, "bDeleteMe").as_bool() || prop(owner, "bDeleteMe").as_bool() || prop(item, "Base").o != owner ||
            (physics != 0 && physics != kPhysTrailer)) {
            it = bone_attachments.erase(it);
            continue;
        }
        Value& loc = prop(item, "Location");
        render::Mat4 at;
        if (bone_coords(owner, static_cast<NameId>(prop(item, "AttachmentBone").i), at)) {
            const Value& rl = prop(item, "RelativeLocation");
            const Value& rr = prop(item, "RelativeRotation");
            std::array<float, 3> rel{}, rot{};
            for (std::size_t k = 0; k < 3 && k < rl.elems.size(); ++k) rel[k] = rl.elems[k].as_float();
            for (std::size_t k = 0; k < 3 && k < rr.elems.size(); ++k) rot[k] = static_cast<float>(rr.elems[k].as_int()) * kRotToRad;
            const render::Mat4 placed = render::multiply(at, render::unreal_transform(rel, rot, {1, 1, 1}));
            for (std::size_t k = 0; k < 3 && k < loc.elems.size(); ++k) loc.elems[k] = Value::flt(placed.m[12 + k]);
            const std::array<int, 3> r = rotator_of(placed);
            Value& item_rot = prop(item, "Rotation");
            for (std::size_t k = 0; k < 3 && k < item_rot.elems.size(); ++k) item_rot.elems[k] = Value::integer(r[k]);
        } else {
            const Value& orot = prop(owner, "Rotation");
            const float yaw = orot.elems.size() > 1 ? orot.elems[1].as_float() * kPi / 32768.0f : 0.0f;
            const Value& at_owner = prop(owner, "Location");
            float o[3] = {0, 0, 0};
            for (std::size_t k = 0; k < 3 && k < at_owner.elems.size(); ++k) o[k] = at_owner.elems[k].as_float();
            const float to[3] = {o[0] + std::cos(yaw) * kForward, o[1] + std::sin(yaw) * kForward, o[2] + kUp};
            for (std::size_t k = 0; k < 3 && k < loc.elems.size(); ++k) loc.elems[k] = Value::flt(to[k]);
            prop(item, "Rotation") = orot;
        }
        ++it;
    }
}

void register_bone_natives(Runtime& rt) {
    auto reg = [&](const char* name, NativeFn fn) { rt.register_native("Actor", name, std::move(fn)); };
    // GetBoneCoords(BoneName): Coords (Origin, XAxis, YAxis, ZAxis) in the
    // world; the actor's own place when it has no such bone.
    reg("GetBoneCoords", [&rt](Frame&, Object* self, std::vector<Value*>& a, Value& r) {
        if (!rt.world || r.elems.size() < 4) return;
        World& w = *rt.world;
        render::Mat4 m;
        const bool found = w.bone_coords(self, static_cast<NameId>(a[0]->i), m);
        if (!found) {
            const Value& l = w.prop(self, "Location");
            m = render::Mat4{};
            for (std::size_t k = 0; k < 3 && k < l.elems.size(); ++k) m.m[12 + k] = l.elems[k].as_float();
        }
        for (std::size_t c = 0; c < 4; ++c) {
            Value& v = r.elems[c];
            const std::size_t col = c == 0 ? 3 : c - 1;
            for (std::size_t k = 0; k < 3 && k < v.elems.size(); ++k) v.elems[k] = Value::flt(m.m[col * 4 + k]);
        }
    });
    // GetBoneRotation(BoneName, Space): 0 relative to its parent, 1 in the world.
    reg("GetBoneRotation", [&rt](Frame& f, Object* self, std::vector<Value*>& a, Value& r) {
        if (!rt.world || r.elems.size() < 3) return;
        std::array<int, 3> rot{};
        const bool world_space = !(f.omitted & 2) && a[1]->as_int() == 1;
        if (!rt.world->bone_rotation(self, static_cast<NameId>(a[0]->i), world_space, rot)) {
            r = rt.world->prop(self, "Rotation");
            return;
        }
        for (std::size_t k = 0; k < 3; ++k) r.elems[k] = Value::integer(rot[k]);
    });
    reg("HasBone", [&rt](Frame&, Object* self, std::vector<Value*>& a, Value& r) {
        r = Value::boolean(rt.world && a[0]->i && rt.world->bone_index(self, static_cast<NameId>(a[0]->i)) >= 0);
    });
    // GetRootLocation/GetRootRotation: the skeleton's root bone in the world.
    reg("GetRootLocation", [&rt](Frame&, Object* self, std::vector<Value*>&, Value& r) {
        if (!rt.world) return;
        render::Mat4 m;
        if (!rt.world->bone_coords(self, 0, m)) {
            r = rt.world->prop(self, "Location");
            return;
        }
        for (std::size_t k = 0; k < 3 && k < r.elems.size(); ++k) r.elems[k] = Value::flt(m.m[12 + k]);
    });
    reg("GetRootRotation", [&rt](Frame&, Object* self, std::vector<Value*>&, Value& r) {
        if (!rt.world) return;
        render::Mat4 m;
        if (!rt.world->bone_coords(self, 0, m)) {
            r = rt.world->prop(self, "Rotation");
            return;
        }
        const std::array<int, 3> rot = rotator_of(m);
        for (std::size_t k = 0; k < 3 && k < r.elems.size(); ++k) r.elems[k] = Value::integer(rot[k]);
    });
}

}  // namespace lapifors::vm
