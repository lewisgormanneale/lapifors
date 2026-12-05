#pragma once

// Skeletal meshes and their animations (.ukx packages): Unreal Engine 2
// SkeletalMesh and MeshAnimation objects, as this game stores them.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package.h"

namespace lapifors::unreal {

using Vec3 = std::array<float, 3>;
using Quat = std::array<float, 4>;  // x, y, z, w

struct MeshBone {
    std::string name;
    std::uint32_t flags = 0;
    Quat orientation{0, 0, 0, 1};  // relative to the parent (the root's is stored conjugated)
    Vec3 position{};               // relative to the parent
    float length = 0;
    Vec3 size{};
    std::int32_t parent = 0;  // the root is its own parent (0)
    std::int32_t children = 0;
};

struct SkeletalWedge {
    std::uint16_t point = 0;
    std::array<float, 2> uv{};
};

struct SkeletalTriangle {
    std::array<std::uint16_t, 3> wedges{};
    std::uint8_t material = 0;  // index into SkeletalMesh::materials
    std::uint8_t aux_material = 0;
    std::uint32_t smoothing_groups = 0;
};

struct VertexInfluence {
    float weight = 0;
    std::uint16_t point = 0;
    std::uint16_t bone = 0;
};

struct MeshMaterial {
    std::uint32_t poly_flags = 0;
    std::int32_t texture = 0;  // index into SkeletalMesh::textures
};

struct SkeletalMesh {
    std::string name;
    std::array<float, 6> bounds{};  // min xyz, max xyz
    std::array<float, 4> sphere{};
    std::int32_t version = 0;
    Vec3 scale{1, 1, 1};
    Vec3 origin{};
    std::array<std::int32_t, 3> rotation_origin{};  // pitch, yaw, roll (65536 = full turn)
    std::vector<ObjectRef> textures;
    std::vector<MeshMaterial> materials;
    std::vector<MeshBone> bones;
    ObjectRef animation = 0;  // default MeshAnimation
    // Full-detail geometry, in the reference (bind) pose.
    std::vector<Vec3> points;
    std::vector<SkeletalWedge> wedges;
    std::vector<SkeletalTriangle> triangles;
    std::vector<VertexInfluence> influences;
    std::size_t lod_count = 0;
    std::vector<std::string> attach_aliases;
    std::vector<std::string> attach_bones;
};

struct AnalogTrack {
    std::uint32_t flags = 0;
    std::vector<Quat> rotations;  // 1 key, or one per time
    std::vector<Vec3> positions;  // 1 key, or one per time
    std::vector<float> times;     // in frames from the start of the sequence
};

struct MotionChunk {
    Vec3 root_speed{};
    float track_time = 0;  // frames
    std::int32_t start_bone = 0;
    std::uint32_t flags = 0;
    std::vector<std::int32_t> bone_indices;
    std::vector<AnalogTrack> tracks;  // one per bone of the animation
    AnalogTrack root_track;
};

struct AnimNotify {
    float time = 0;  // 0..1 through the sequence
    std::string function;
    ObjectRef object = 0;
};

struct AnimSequence {
    std::string name;
    std::vector<std::string> groups;
    std::int32_t start_frame = 0;
    std::int32_t num_frames = 0;
    float rate = 0;  // frames per second
    float unknown = 0;
    std::vector<AnimNotify> notifies;
};

struct AnimBone {
    std::string name;
    std::uint32_t flags = 0;
    std::int32_t parent = 0;
};

struct MeshAnimation {
    std::string name;
    std::int32_t version = 0;
    std::vector<AnimBone> bones;
    std::vector<MotionChunk> moves;        // one per sequence
    std::vector<AnimSequence> sequences;
};

std::optional<SkeletalMesh> read_skeletal_mesh(const Package& pkg, ObjectRef ref, std::string& error);
std::optional<MeshAnimation> read_mesh_animation(const Package& pkg, ObjectRef ref, std::string& error);

// Consistency checks; each returns the problems found (empty when fine).
std::vector<std::string> validate(const SkeletalMesh& mesh);
std::vector<std::string> validate(const MeshAnimation& anim);

}  // namespace lapifors::unreal
