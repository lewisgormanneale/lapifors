#include "unreal/pose.h"

#include <algorithm>
#include <cmath>

#include "platform/text.h"

// Unreal stores bone rotations as the conjugate (inverse) of the rotation that
// maps the bone's space into its parent's, except for the root bone. Key tracks in
// animations follow the same rule. Key times are in frames from the start.

namespace lapifors::unreal {

namespace {

Quat conjugate(const Quat& q) { return {-q[0], -q[1], -q[2], q[3]}; }

Quat multiply(const Quat& a, const Quat& b) {
    return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
            a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
            a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}

Quat normalize(Quat q) {
    float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (len <= 0) return {0, 0, 0, 1};
    for (auto& c : q) c /= len;
    return q;
}

Vec3 rotate(const Quat& q, const Vec3& v) {
    Quat p{v[0], v[1], v[2], 0};
    Quat r = multiply(multiply(q, p), conjugate(q));
    return {r[0], r[1], r[2]};
}

Quat slerp(const Quat& a, Quat b, float t) {
    float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (dot < 0) {
        for (auto& c : b) c = -c;
        dot = -dot;
    }
    if (dot > 0.9995f) {
        Quat r;
        for (int i = 0; i < 4; ++i) r[i] = a[i] + (b[i] - a[i]) * t;
        return normalize(r);
    }
    float theta = std::acos(std::min(dot, 1.0f));
    float s = std::sin(theta);
    float wa = std::sin((1 - t) * theta) / s, wb = std::sin(t * theta) / s;
    return {a[0] * wa + b[0] * wb, a[1] * wa + b[1] * wb, a[2] * wa + b[2] * wb, a[3] * wa + b[3] * wb};
}

// A bone's transform relative to its parent, from Unreal's stored rotation.
BoneTransform local(const Quat& stored, const Vec3& position, bool root) {
    return {normalize(root ? stored : conjugate(stored)), position};
}

// The value of a track at `frame`.
BoneTransform sample(const AnalogTrack& t, float frame, bool root) {
    auto pick = [&](std::size_t n, std::size_t& a, std::size_t& b, float& f) {
        a = b = 0;
        f = 0;
        if (n <= 1 || t.times.size() != n) return;
        if (frame <= t.times.front()) return;
        if (frame >= t.times.back()) {
            a = b = n - 1;
            return;
        }
        auto it = std::upper_bound(t.times.begin(), t.times.end(), frame);
        b = static_cast<std::size_t>(it - t.times.begin());
        a = b - 1;
        float span = t.times[b] - t.times[a];
        f = span > 0 ? (frame - t.times[a]) / span : 0;
    };
    std::size_t a, b;
    float f;
    pick(t.rotations.size(), a, b, f);
    Quat q = slerp(normalize(t.rotations[a]), normalize(t.rotations[b]), f);
    pick(t.positions.size(), a, b, f);
    Vec3 p;
    for (int i = 0; i < 3; ++i) p[i] = t.positions[a][i] + (t.positions[b][i] - t.positions[a][i]) * f;
    return local(q, p, root);
}

}  // namespace

BoneTransform compose(const BoneTransform& parent, const BoneTransform& child) {
    Vec3 p = rotate(parent.rotation, child.translation);
    for (int i = 0; i < 3; ++i) p[i] += parent.translation[i];
    return {normalize(multiply(parent.rotation, child.rotation)), p};
}

BoneTransform inverse(const BoneTransform& t) {
    Quat q = conjugate(t.rotation);
    Vec3 p = rotate(q, t.translation);
    return {q, {-p[0], -p[1], -p[2]}};
}

Vec3 transform_point(const BoneTransform& t, const Vec3& p) {
    Vec3 r = rotate(t.rotation, p);
    for (int i = 0; i < 3; ++i) r[i] += t.translation[i];
    return r;
}

std::vector<BoneTransform> reference_pose(const SkeletalMesh& mesh) {
    std::vector<BoneTransform> world(mesh.bones.size());
    for (std::size_t i = 0; i < mesh.bones.size(); ++i) {
        const auto& b = mesh.bones[i];
        BoneTransform l = local(b.orientation, b.position, i == 0);
        world[i] = i == 0 ? l : compose(world[static_cast<std::size_t>(b.parent)], l);
    }
    return world;
}

std::vector<int> bone_tracks(const SkeletalMesh& mesh, const MeshAnimation& anim) {
    std::vector<int> tracks(mesh.bones.size(), -1);
    for (std::size_t i = 0; i < mesh.bones.size(); ++i)
        for (std::size_t k = 0; k < anim.bones.size(); ++k)
            if (iequals(anim.bones[k].name, mesh.bones[i].name)) {
                tracks[i] = static_cast<int>(k);
                break;
            }
    return tracks;
}

std::optional<std::vector<BoneTransform>> animated_pose(const SkeletalMesh& mesh, const MeshAnimation& anim,
                                                        std::size_t seq, float frame, std::string& error) {
    return animated_pose(mesh, anim, bone_tracks(mesh, anim), seq, frame, error);
}

std::optional<std::vector<BoneTransform>> animated_pose(const SkeletalMesh& mesh, const MeshAnimation& anim,
                                                        const std::vector<int>& tracks, std::size_t seq, float frame,
                                                        std::string& error) {
    if (seq >= anim.moves.size() || seq >= anim.sequences.size()) {
        error = "no such sequence";
        return std::nullopt;
    }
    const MotionChunk& move = anim.moves[seq];
    if (move.tracks.size() != anim.bones.size()) {
        error = "the sequence has the wrong number of tracks";
        return std::nullopt;
    }
    if (tracks.size() != mesh.bones.size()) return animated_pose(mesh, anim, bone_tracks(mesh, anim), seq, frame, error);
    std::vector<BoneTransform> world(mesh.bones.size());
    for (std::size_t i = 0; i < mesh.bones.size(); ++i) {
        const auto& b = mesh.bones[i];
        const bool root = i == 0;
        const int k = tracks[i];
        const BoneTransform l = k >= 0 ? sample(move.tracks[static_cast<std::size_t>(k)], frame, root) : local(b.orientation, b.position, root);
        world[i] = root ? l : compose(world[static_cast<std::size_t>(b.parent)], l);
    }
    return world;
}

std::vector<Vec3> skin(const SkeletalMesh& mesh, const std::vector<BoneTransform>& pose) {
    const auto ref = reference_pose(mesh);
    std::vector<BoneTransform> delta(pose.size());
    for (std::size_t i = 0; i < pose.size() && i < ref.size(); ++i) delta[i] = compose(pose[i], inverse(ref[i]));

    std::vector<Vec3> out(mesh.points.size(), Vec3{0, 0, 0});
    std::vector<float> total(mesh.points.size(), 0.0f);
    for (const auto& inf : mesh.influences) {
        if (inf.point >= out.size() || inf.bone >= delta.size()) continue;
        Vec3 p = transform_point(delta[inf.bone], mesh.points[inf.point]);
        for (int k = 0; k < 3; ++k) out[inf.point][k] += p[k] * inf.weight;
        total[inf.point] += inf.weight;
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (total[i] > 0) {
            for (auto& c : out[i]) c /= total[i];
        } else {
            out[i] = delta.empty() ? mesh.points[i] : transform_point(delta[0], mesh.points[i]);
        }
    }
    return out;
}

}  // namespace lapifors::unreal
