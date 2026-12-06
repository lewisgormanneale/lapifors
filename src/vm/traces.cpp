// Traces that hit actors: Actor.TraceActors, as Unreal's MultiLineCheck with
// TRACE_AllColliding gives them. Every colliding actor whose collision
// cylinder the segment enters (grown by the trace's extent) before the level's
// geometry stops it, nearest first, then the level itself. Movers are hit by
// their shape (World::trace).

#include <algorithm>
#include <cmath>

#include "vm/world.h"

namespace lapifors::vm {

namespace {

using unreal::Vec3;

Vec3 vec_of(const Value& v) {
    Vec3 out{};
    for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
    return out;
}

// Where a segment enters an upright cylinder (0..1 along it), if it does; a
// segment that starts inside does not hit it, as in Unreal.
bool enter_cylinder(const Vec3& s, const Vec3& e, const Vec3& c, float r, float h, float& time, Vec3& normal) {
    const float dx = e[0] - s[0], dy = e[1] - s[1], dz = e[2] - s[2];
    const float ox = s[0] - c[0], oy = s[1] - c[1], oz = s[2] - c[2];
    const bool inside_xy = ox * ox + oy * oy <= r * r;
    if (inside_xy && std::fabs(oz) <= h) return false;
    float t0 = 0, t1 = 1;
    Vec3 n{};
    // The infinite cylinder's side.
    const float a = dx * dx + dy * dy;
    if (a < 1e-8f) {
        if (!inside_xy) return false;
    } else {
        const float b = 2 * (ox * dx + oy * dy), k = ox * ox + oy * oy - r * r;
        const float disc = b * b - 4 * a * k;
        if (disc < 0) return false;
        const float q = std::sqrt(disc);
        const float in = (-b - q) / (2 * a), out = (-b + q) / (2 * a);
        if (in > t0) {
            t0 = in;
            n = {ox + dx * in, oy + dy * in, 0};
        }
        t1 = std::min(t1, out);
    }
    // The caps.
    if (std::fabs(dz) < 1e-8f) {
        if (std::fabs(oz) > h) return false;
    } else {
        float in = (-h - oz) / dz, out = (h - oz) / dz;
        float nz = -1;
        if (in > out) std::swap(in, out), nz = 1;
        if (in > t0) {
            t0 = in;
            n = {0, 0, nz};
        }
        t1 = std::min(t1, out);
    }
    if (t0 > t1 || t0 > 1 || t0 < 0) return false;
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    normal = len > 0 ? Vec3{n[0] / len, n[1] / len, n[2] / len} : Vec3{0, 0, 1};
    time = t0;
    return true;
}

}  // namespace

std::vector<World::ActorHit> World::trace_actors(const Vec3& start, const Vec3& end, const Vec3& extent, Object* source) {
    std::vector<ActorHit> hits;
    Object* mover = nullptr;
    const auto level_hit = trace(start, end, &mover);
    const float stop = level_hit ? level_hit->time : 1.0f;
    const bool zero_extent = extent[0] == 0 && extent[1] == 0 && extent[2] == 0;
    for (Object* a : actors) {
        if (a == source || a == level || prop(a, "bDeleteMe").as_bool() || !prop(a, "bCollideActors").as_bool()) continue;
        if (!collides_as_cylinder(a) || is_mover(a)) continue;
        if (!prop(a, zero_extent ? "bBlockZeroExtentTraces" : "bBlockNonZeroExtentTraces").as_bool()) continue;
        const float r = prop(a, "CollisionRadius").as_float() + std::max(extent[0], extent[1]);
        const float h = prop(a, "CollisionHeight").as_float() + extent[2];
        if (r <= 0 || h <= 0) continue;
        float t = 0;
        Vec3 n{};
        if (!enter_cylinder(start, end, vec_of(prop(a, "Location")), r, h, t, n) || t >= stop) continue;
        ActorHit hit;
        hit.actor = a;
        hit.time = t;
        for (std::size_t k = 0; k < 3; ++k) hit.location[k] = start[k] + (end[k] - start[k]) * t;
        hit.normal = n;
        hits.push_back(hit);
    }
    std::sort(hits.begin(), hits.end(), [](const ActorHit& x, const ActorHit& y) { return x.time < y.time; });
    if (level_hit) hits.push_back({mover ? mover : level, level_hit->time, level_hit->location, level_hit->normal});
    return hits;
}

}  // namespace lapifors::vm
