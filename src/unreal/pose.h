#pragma once

// Posing skeletal meshes: bone transforms for the reference pose or a frame of an
// animation sequence, and skinning the mesh's points with them.

#include <optional>
#include <string>
#include <vector>

#include "unreal/skeletal.h"

namespace lapifors::unreal {

// A rigid transform: p' = rotation * p + translation (rotation as a unit quaternion).
struct BoneTransform {
    Quat rotation{0, 0, 0, 1};
    Vec3 translation{};
};

BoneTransform compose(const BoneTransform& parent, const BoneTransform& child);
BoneTransform inverse(const BoneTransform& t);
Vec3 transform_point(const BoneTransform& t, const Vec3& p);

// Mesh-space transforms of the mesh's bones in the reference pose.
std::vector<BoneTransform> reference_pose(const SkeletalMesh& mesh);

// Mesh-space transforms of the mesh's bones at `frame` (0 .. num_frames) of
// sequence `seq`. Bones the animation does not move keep their reference pose.
std::optional<std::vector<BoneTransform>> animated_pose(const SkeletalMesh& mesh, const MeshAnimation& anim,
                                                        std::size_t seq, float frame, std::string& error);
// For each of the mesh's bones, the animation's track that moves it (the
// first whose bone has the same name, case ignored), or -1. Posing many
// frames of one mesh and animation can match the names once with this.
std::vector<int> bone_tracks(const SkeletalMesh& mesh, const MeshAnimation& anim);
// animated_pose with `tracks` from bone_tracks(mesh, anim) (matched again
// when it does not have one entry per bone).
std::optional<std::vector<BoneTransform>> animated_pose(const SkeletalMesh& mesh, const MeshAnimation& anim,
                                                        const std::vector<int>& tracks, std::size_t seq, float frame,
                                                        std::string& error);

// Points moved from the reference pose to `pose` with linear blend skinning.
// Points without influences follow the root bone.
std::vector<Vec3> skin(const SkeletalMesh& mesh, const std::vector<BoneTransform>& pose);

}  // namespace lapifors::unreal
