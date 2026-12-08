// Traces that hit actors: Actor.TraceActors, as Unreal's MultiLineCheck with
// TRACE_AllColliding gives them. Every colliding actor whose collision
// cylinder the segment enters (grown by the trace's extent) before the level's
// geometry stops it, nearest first, then the level itself. Movers are hit by
// their shape (World::trace).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>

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
    if (!volume_class_) volume_class_ = rt.find_class("Engine", "Volume");
    Object* mover = nullptr;
    const auto level_hit = trace(start, end, &mover);
    const float stop = level_hit ? level_hit->time : 1.0f;
    const bool zero_extent = extent[0] == 0 && extent[1] == 0 && extent[2] == 0;
    for (Object* a : actors) {
        if (a == source || a == level || prop(a, "bDeleteMe").as_bool() || !prop(a, "bCollideActors").as_bool()) continue;
        // Volumes are met by their brush (KW finds water surfaces this way).
        if (volume_class_ && a->is_a(volume_class_)) {
            ActorHit hit;
            if (!zero_extent || !volume_line(a, start, end, hit.time, hit.normal) || hit.time >= stop) continue;
            hit.actor = a;
            for (std::size_t k = 0; k < 3; ++k) hit.location[k] = start[k] + (end[k] - start[k]) * hit.time;
            hits.push_back(hit);
            continue;
        }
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

// PHYS_Projectile: fly along Velocity. The flight sweeps the projectile's
// cylinder through colliding actors, touching each it meets (spells reach
// their targets in Touch, and are fast enough to pass through a trigger in
// one tick), and stops at the level's geometry with HitWall.
void World::move_projectile(Object* a, float dt) {
    const Vec3 vel = vec_of(prop(a, "Velocity"));
    if (vel[0] == 0 && vel[1] == 0 && vel[2] == 0) return;
    const Vec3 start = vec_of(prop(a, "Location"));
    const Vec3 end{start[0] + vel[0] * dt, start[1] + vel[1] * dt, start[2] + vel[2] * dt};
    auto put = [&](const Vec3& at) {
        Value& loc = prop(a, "Location");
        for (std::size_t k = 0; k < 3 && k < loc.elems.size(); ++k) loc.elems[k] = Value::flt(at[k]);
    };
    auto along = [&](float t) { return Vec3{start[0] + (end[0] - start[0]) * t, start[1] + (end[1] - start[1]) * t, start[2] + (end[2] - start[2]) * t}; };
    Object* wall = nullptr;
    std::optional<unreal::BspHit> level_hit;
    if (prop(a, "bCollideWorld").as_bool()) level_hit = trace(start, end, &wall);
    const float stop = level_hit ? level_hit->time : 1.0f;
    if (!volume_class_) volume_class_ = rt.find_class("Engine", "Volume");
    if (prop(a, "bCollideActors").as_bool()) {
        const float pr = prop(a, "CollisionRadius").as_float(), ph = prop(a, "CollisionHeight").as_float();
        std::vector<std::pair<float, Object*>> met;
        for (Object* o : actors) {
            if (o == a || o == level || prop(o, "bDeleteMe").as_bool() || !prop(o, "bCollideActors").as_bool() || is_mover(o)) continue;
            if (volume_class_ && o->is_a(volume_class_)) continue;  // volumes touch by shape (update_touching)
            const float r = prop(o, "CollisionRadius").as_float() + pr, h = prop(o, "CollisionHeight").as_float() + ph;
            if (r <= 0 || h <= 0) continue;
            float t = 0;
            Vec3 n{};
            if (enter_cylinder(start, end, vec_of(prop(o, "Location")), r, h, t, n) && t <= stop) met.push_back({t, o});
        }
        std::sort(met.begin(), met.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
        for (const auto& [t, o] : met) {
            const auto pair = a < o ? std::make_pair(a, o) : std::make_pair(o, a);
            if (touching_.count(pair) || prop(o, "bDeleteMe").as_bool()) continue;
            touching_.insert(pair);
            put(along(t));
            if (std::getenv("LAPIFORS_PROJ_LOG"))
                std::fprintf(stderr, "projectile: %s touches %s at %.2f\n", rt.describe(Value::object(a)).c_str(),
                             rt.describe(Value::object(o)).c_str(), t);
            rt.call(a, "Touch", {Value::object(o)});
            if (!prop(o, "bDeleteMe").as_bool() && !prop(a, "bDeleteMe").as_bool()) rt.call(o, "Touch", {Value::object(a)});
            // A spell that hit something stops (it changes physics or is destroyed).
            if (prop(a, "bDeleteMe").as_bool() || prop(a, "Physics").as_int() != kPhysProjectile) return;
        }
    }
    if (std::getenv("LAPIFORS_PROJ_LOG"))
        std::fprintf(stderr, "projectile: %s at (%.0f %.0f %.0f) vel (%.0f %.0f %.0f)%s\n", rt.describe(Value::object(a)).c_str(), start[0],
                     start[1], start[2], vel[0], vel[1], vel[2], level_hit ? " hits a wall" : "");
    if (level_hit) {
        // Stand just off the wall, as the engine does, then tell the projectile.
        const float len = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]) * dt;
        const float back = len > 0 ? std::min(level_hit->time, 1.0f / len) : 0.0f;
        put(along(level_hit->time - back));
        Value normal = prop(a, "Velocity");
        for (std::size_t k = 0; k < 3 && k < normal.elems.size(); ++k) normal.elems[k] = Value::flt(level_hit->normal[k]);
        rt.call(a, "HitWall", {normal, Value::object(wall ? wall : level)});
        return;
    }
    put(end);
}

// PHYS_Rotating: turn by RotationRate (spinning pickups).
void World::rotate_actor(Object* a, float dt) {
    Value& rot = prop(a, "Rotation");
    const Value& rate = prop(a, "RotationRate");
    for (std::size_t k = 0; k < 3 && k < rot.elems.size() && k < rate.elems.size(); ++k) {
        const int step = static_cast<int>(std::lround(rate.elems[k].as_float() * dt));
        rot.elems[k] = Value::integer((rot.elems[k].as_int() + step) & 65535);
    }
}

// PHYS_Trailer: stay on the owner (a spell charging on the wand tip follows
// Harry; effects follow what spawned them).
void World::trail_owner(Object* a) {
    Object* owner = prop(a, "Owner").o;
    if (!owner || prop(owner, "bDeleteMe").as_bool()) return;
    Value& loc = prop(a, "Location");
    const Value& to = prop(owner, "Location");
    for (std::size_t k = 0; k < 3 && k < loc.elems.size() && k < to.elems.size(); ++k) loc.elems[k] = to.elems[k];
    if (prop(a, "bTrailerSameRotation").as_bool()) prop(a, "Rotation") = prop(owner, "Rotation");
}

// Bone attachments follow their owner. With no posed skeleton, they are held
// where a hand would be: a little in front of the owner, at chest height.
void World::place_bone_attachments() {
    constexpr float kForward = 20.0f, kUp = 15.0f;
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
        const Vec3 at = vec_of(prop(owner, "Location"));
        const Value& rot = prop(owner, "Rotation");
        const float yaw = rot.elems.size() > 1 ? rot.elems[1].as_float() * 3.14159265f / 32768.0f : 0.0f;
        Value& loc = prop(item, "Location");
        const Vec3 to{at[0] + std::cos(yaw) * kForward, at[1] + std::sin(yaw) * kForward, at[2] + kUp};
        for (std::size_t k = 0; k < 3 && k < loc.elems.size(); ++k) loc.elems[k] = Value::flt(to[k]);
        prop(item, "Rotation") = rot;
        ++it;
    }
}

}  // namespace lapifors::vm
