// Bone positions for scripts (GetBoneCoords): the actor's skeletal mesh posed
// with its animation channels and placed in the world as it is drawn. KW's
// climbing follows a hidden actor's root bone through a climb animation, and
// its head look aims from the head bone.

#include <cmath>

#include "app/actor_draw.h"
#include "scene/actor_mesh.h"
#include "vm/world.h"

namespace lapifors::vm {

bool World::bone_coords(Object* actor, NameId bone, unreal::Vec3& origin, unreal::Vec3 axes[3]) {
    if (!actor || !bone || prop(actor, "DrawType").as_int() != 2) return false;
    Object* mesh = prop(actor, "Mesh").o;
    if (!mesh || !mesh->source) return false;
    auto it = bone_models.find(mesh);
    if (it == bone_models.end()) {
        std::string error;
        auto model = scene::build_actor_model(rt.packages(), mesh->source, error);
        it = bone_models.emplace(mesh, model ? std::make_shared<scene::ActorModel>(std::move(*model)) : nullptr).first;
    }
    const scene::ActorModel* model = it->second.get();
    if (!model) return false;
    const int index = scene::find_bone(*model, name_text(bone));
    if (index < 0) return false;
    std::vector<unreal::BoneTransform> bones;
    const std::vector<scene::AnimLayer> layers = actor_anim_layers(*this, actor);
    std::vector<std::vector<render::Vertex>> parts;
    if (layers.empty() || !scene::pose_actor_layers(*model, layers, parts, bones)) bones = unreal::reference_pose(model->mesh);
    if (static_cast<std::size_t>(index) >= bones.size()) return false;
    const render::Mat4 world = render::multiply(actor_mesh_transform(rt, actor, model->drawable),
                                                scene::bone_matrix(bones[static_cast<std::size_t>(index)]));
    origin = {world.m[12], world.m[13], world.m[14]};
    for (int c = 0; c < 3; ++c) {
        unreal::Vec3 v{world.m[c * 4], world.m[c * 4 + 1], world.m[c * 4 + 2]};
        const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (len > 1e-6f) v = {v[0] / len, v[1] / len, v[2] / len};
        axes[c] = v;
    }
    return true;
}

}  // namespace lapifors::vm
