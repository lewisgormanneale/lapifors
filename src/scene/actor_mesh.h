#pragma once

// Drawable geometry for an actor's skeletal mesh, in the mesh's reference
// pose, with its materials resolved. The engine places it at the actor each
// frame; this only reads the package (no GPU, no game state).

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "render/types.h"
#include "scene/level_scene.h"
#include "unreal/package_set.h"
#include "unreal/pose.h"
#include "unreal/skeletal.h"

namespace lapifors::scene {

struct ActorMesh {
    // One mesh per material, textures indexed into `textures`.
    std::vector<SceneMesh> meshes;
    std::vector<SceneTexture> textures;
    // Per part: the mesh's texture slot (an actor's Skins[slot] replaces it)
    // and the material's poly flags (masked, translucent...).
    std::vector<std::size_t> slots;
    std::vector<std::uint32_t> poly_flags;
    // Per texture slot: the mesh's own material (empty when it has none).
    std::vector<unreal::ObjectHandle> slot_materials;
    // Mesh space to actor space: the mesh's own scale, origin and rotation.
    render::Mat4 local;
    // The same without the origin: KW's bottom-aligned meshes skip it
    // (Engine.dll USkeletalMeshInstance, see actor_mesh_transform).
    render::Mat4 local_without_origin;
    // The lowest point of the reference pose, in actor space (after `local`):
    // the bottom of the mesh's visual bounds.
    float bottom = 0;
    // The bottom of the mesh's stored bounding box, in actor space.
    float box_bottom = 0;
};

// A material decoded for drawing on a skeletal mesh: its texture, and how it
// blends once the mesh material's poly flags are applied. Opaque textures get
// full alpha, so the renderer's alpha test keeps every texel.
struct ActorMaterial {
    std::string name;
    unreal::RgbaImage image;
    unreal::BlendMode blend = unreal::BlendMode::Opaque;
    std::string movie;  // a MovieTexture's Bink file, played on the texture
};
std::optional<ActorMaterial> load_actor_material(unreal::PackageSet& set, unreal::ObjectHandle material,
                                                 std::uint32_t poly_flags, std::string& error);

std::optional<ActorMesh> build_actor_mesh(unreal::PackageSet& set, unreal::ObjectHandle mesh, std::string& error);

// A skeletal mesh that can be posed: the drawable parts plus what posing
// needs (the mesh, its default animation, and which wedge each part vertex is).
struct ActorModel {
    unreal::SkeletalMesh mesh;
    std::optional<unreal::MeshAnimation> animation;
    std::vector<int> bone_tracks;  // unreal::bone_tracks(mesh, *animation)
    ActorMesh drawable;
    std::vector<std::vector<std::uint16_t>> part_wedges;  // per part, per vertex
};

std::optional<ActorModel> build_actor_model(unreal::PackageSet& set, unreal::ObjectHandle mesh, std::string& error);
// With `drawable_parts` false: only the skeleton, animation and the mesh's
// own transform (drawable.local), for posing bones without drawing.
std::optional<ActorModel> build_actor_model(unreal::PackageSet& set, unreal::ObjectHandle mesh, std::string& error,
                                            bool drawable_parts);

// Each part's vertices with the mesh posed at `frame` (0..1 through the
// sequence); false when the sequence is not in the mesh's animation.
bool pose_actor_model(const ActorModel& model, std::string_view sequence, float frame,
                      std::vector<std::vector<render::Vertex>>& parts);
// The same, also giving the posed bones (mesh space), for attachments.
bool pose_actor_model(const ActorModel& model, std::string_view sequence, float frame,
                      std::vector<std::vector<render::Vertex>>& parts, std::vector<unreal::BoneTransform>& bones);

// One animation channel for layered posing: channel 0 first (its alpha and
// bone are ignored), then each higher channel blended over the result for
// the bones under `bone` (all bones when empty) by `alpha`, as UE2's
// AnimBlendParams channels are.
struct AnimLayer {
    std::string sequence;
    float frame = 0;  // 0..1 through the sequence
    float alpha = 1;
    std::string bone;
    // Move only the bones the sequence moves away from its first frame (a
    // face shape such as a mouth position, kept as rest and target frames).
    bool changed_only = false;
};
// A turn a script gives one bone on top of its animation (UE2's
// SetBoneRotation): an Unreal rotator, in radians, in the bone's own space,
// weighted by alpha.
struct BoneTurn {
    std::string bone;
    float pitch = 0, yaw = 0, roll = 0;
    float alpha = 1;
};
// Poses with the layers (a base layer whose sequence is missing leaves the
// reference pose), then the bone turns; false when no layer could be posed.
bool pose_actor_layers(const ActorModel& model, const std::vector<AnimLayer>& layers,
                       std::vector<std::vector<render::Vertex>>& parts, std::vector<unreal::BoneTransform>& bones,
                       const std::vector<BoneTurn>& turns = {});
// The same pose's bones only (mesh space), without skinning the mesh: for
// the game logic's bone queries.
bool pose_actor_bones(const ActorModel& model, const std::vector<AnimLayer>& layers,
                      std::vector<unreal::BoneTransform>& bones_out, const std::vector<BoneTurn>& turns = {});

// Only the bones (mesh space) of that pose.
bool pose_actor_bones(const ActorModel& model, const std::vector<AnimLayer>& layers,
                      std::vector<unreal::BoneTransform>& bones);

// A bone's index by name (case ignored), or -1.
int find_bone(const ActorModel& model, std::string_view name);
// A bone transform as a matrix (bone space to mesh space).
render::Mat4 bone_matrix(const unreal::BoneTransform& bone);

}  // namespace lapifors::scene
