// Traces that hit actors: Actor.TraceActors, as Unreal's MultiLineCheck with
// TRACE_AllColliding gives them. Every colliding actor whose collision
// cylinder the segment enters (grown by the trace's extent) before the level's
// geometry stops it, nearest first, then the level itself. Movers are hit by
// their shape (World::trace).

#include <algorithm>
#include <array>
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

// Unreal's Trace with an Extent sweeps a box (half sizes `extent`) and
// returns where the box's centre stops. Lines run from points on the box's
// leading faces (its corners, edge middles and face centres) and the
// earliest hit stops the box; only surfaces the lines cross count, so a box
// resting against a wall or floor isn't stuck in it.
std::optional<unreal::BspHit> World::trace_extent(const Vec3& start, const Vec3& end, const Vec3& extent, Object** hit_actor) const {
    if (extent[0] <= 0 && extent[1] <= 0 && extent[2] <= 0) return trace(start, end, hit_actor);
    const Vec3 d{end[0] - start[0], end[1] - start[1], end[2] - start[2]};
    struct PolygonMode {
        bool& flag;
        bool old;
        ~PolygonMode() { flag = old; }
    } polygon_mode{polygon_traces_, polygon_traces_};
    polygon_traces_ = true;
    std::optional<unreal::BspHit> best;
    Object* best_actor = nullptr;
    for (int i = -1; i <= 1; ++i)
        for (int j = -1; j <= 1; ++j)
            for (int k = -1; k <= 1; ++k) {
                const int o[3] = {i, j, k};
                bool leading = false;
                for (int ax = 0; ax < 3; ++ax)
                    if (o[ax] != 0 && d[ax] != 0 && (o[ax] > 0) == (d[ax] > 0)) leading = true;
                if (!leading) continue;
                const Vec3 off{extent[0] * i, extent[1] * j, extent[2] * k};
                Object* who = nullptr;
                auto hit = trace({start[0] + off[0], start[1] + off[1], start[2] + off[2]}, {end[0] + off[0], end[1] + off[1], end[2] + off[2]}, &who);
                if (hit && (!best || hit->time < best->time)) {
                    best = hit;
                    best_actor = who;
                }
            }
    if (!best) return best;
    for (int ax = 0; ax < 3; ++ax) best->location[ax] = start[ax] + d[ax] * best->time;
    if (hit_actor) *hit_actor = best_actor;
    return best;
}

std::vector<World::ActorHit> World::trace_actors(const Vec3& start, const Vec3& end, const Vec3& extent, Object* source) {
    std::vector<ActorHit> hits;
    if (!volume_class_) volume_class_ = rt.find_class("Engine", "Volume");
    Object* mover = nullptr;
    const auto level_hit = trace(start, end, &mover);
    const float stop = level_hit ? level_hit->time : 1.0f;
    const bool zero_extent = extent[0] == 0 && extent[1] == 0 && extent[2] == 0;
    // Colliders whose cylinder, grown by the extent, may reach the segment.
    const float grow = std::max({0.0f, extent[0], extent[1]});
    const std::vector<Object*>& all = colliders();
    for (std::uint32_t i : colliders_near(std::min(start[0], end[0]) - grow, std::min(start[1], end[1]) - grow,
                                          std::max(start[0], end[0]) + grow, std::max(start[1], end[1]) + grow)) {
        Object* a = all[i];
        if (a == source || a == level) continue;
        const CollisionProps c = collision_props(a);
        if (c.b(c.DeleteMe) || !c.b(c.CollideActors)) continue;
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
        if (!c.b(zero_extent ? c.BlockZeroExtent : c.BlockExtent)) continue;
        const float r = c.f(c.Radius) + std::max(extent[0], extent[1]);
        const float h = c.f(c.Height) + extent[2];
        if (r <= 0 || h <= 0) continue;
        float t = 0;
        Vec3 n{};
        Vec3 centre = vec_of(prop(a, "Location"));
        centre[2] -= cylinder_drop(rt, a);
        if (!enter_cylinder(start, end, centre, r, h, t, n) || t >= stop) continue;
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
        for (Object* o : colliders()) {
            if (o == a || o == level || prop(o, "bDeleteMe").as_bool() || !prop(o, "bCollideActors").as_bool() || is_mover(o)) continue;
            if (volume_class_ && o->is_a(volume_class_)) continue;  // volumes touch by shape (update_touching)
            const float r = prop(o, "CollisionRadius").as_float() + pr, h = prop(o, "CollisionHeight").as_float() + ph;
            if (r <= 0 || h <= 0) continue;
            float t = 0;
            Vec3 n{};
            // Both cylinders may sit below their actors' locations.
            Vec3 centre = vec_of(prop(o, "Location"));
            centre[2] += cylinder_drop(rt, a) - cylinder_drop(rt, o);
            if (enter_cylinder(start, end, centre, r, h, t, n) && t <= stop) met.push_back({t, o});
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

// Unreal's fixedTurn: from `current` toward `desired` the short way round,
// at most `delta` (all in rotator units).
int fixed_turn(int current, int desired, int delta) {
    current &= 0xFFFF;
    desired &= 0xFFFF;
    if (delta == 0) return current;
    delta = std::abs(delta);
    int result = current;
    if (current > desired) {
        if (current - desired < 32768) result -= std::min(current - desired, delta);
        else result += std::min(desired + 65536 - current, delta);
    } else {
        if (desired - current < 32768) result += std::min(desired - current, delta);
        else result -= std::min(current + 65536 - desired, delta);
    }
    return result & 0xFFFF;
}

// Unreal's AActor::physicsRotation, for any actor with physics that is not a
// controlled pawn: bFixedRotationDir spins it by RotationRate; bRotateToDesired
// turns each axis toward DesiredRotation at RotationRate (pickups spin,
// cameras and flying creatures turn), and EndedRotation is sent on arrival.
void World::physics_rotation(Object* a, float dt) {
    const bool to_desired = prop(a, "bRotateToDesired").as_bool(), fixed = prop(a, "bFixedRotationDir").as_bool();
    if (!to_desired && !fixed) return;
    Value& rot = prop(a, "Rotation");
    const Value& rate = prop(a, "RotationRate");
    const Value& desired = prop(a, "DesiredRotation");
    if (rot.elems.size() < 3 || rate.elems.size() < 3 || desired.elems.size() < 3) return;
    bool turned = false, there = true;
    for (std::size_t k = 0; k < 3; ++k) {
        const int now = rot.elems[k].as_int(), want = desired.elems[k].as_int();
        const int delta = static_cast<int>(rate.elems[k].as_float() * dt);
        int next = now;
        if (delta != 0 && (!to_desired || ((want - now) & 0xFFFF) != 0))
            next = fixed ? (now + delta) & 0xFFFF : fixed_turn(now, want, delta);
        if (next != now) {
            rot.elems[k] = Value::integer(next);
            turned = true;
        }
        if (((want - next) & 0xFFFF) != 0) there = false;
    }
    if (turned && to_desired && there && !fixed) rt.call(a, "EndedRotation", {});
}

// PHYS_Flying and PHYS_Swimming (Unreal's physFlying, physSwimming and
// calcVelocity): Acceleration steers the velocity in three dimensions, the
// volume's fluid friction slows it, a swimmer sinks or floats by Buoyancy
// against Mass, and speed is held to AirSpeed or WaterSpeed. The move stops
// at walls and slides along them. A swimmer that leaves the water falls.
void World::fly_or_swim(Object* a, float dt) {
    const int physics = prop(a, "Physics").as_int();
    const bool swimming = physics == kPhysSwimming;
    Object* volume = prop(a, "PhysicsVolume").o;
    if (swimming && !(volume && prop(volume, "bWaterVolume").as_bool())) {
        prop(a, "Physics") = Value::byte(2);  // PHYS_Falling
        return;
    }
    const float friction = 0.5f * (volume ? prop(volume, "FluidFriction").as_float() : 0.0f);
    Vec3 vel = vec_of(prop(a, "Velocity"));
    const Vec3 old_vel = vel;
    const Vec3 acc = vec_of(prop(a, "Acceleration"));
    const float acc_len = std::sqrt(acc[0] * acc[0] + acc[1] * acc[1] + acc[2] * acc[2]);
    const float speed_now = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    for (std::size_t k = 0; k < 3; ++k) {
        const float dir = acc_len > 0 ? acc[k] / acc_len : 0.0f;
        vel[k] -= (vel[k] - dir * speed_now) * dt * friction;  // turn toward the acceleration
        vel[k] = vel[k] * (1.0f - friction * dt) + acc[k] * dt;
    }
    if (swimming) {
        const float mass = prop(a, "Mass").as_float();
        const float buoyancy = mass > 0 ? prop(a, "Buoyancy").as_float() / mass : 1.0f;
        const float gravity = volume ? vec_of(prop(volume, "Gravity"))[2] : -950.0f;  // PhysicsVolume's default
        vel[2] += gravity * dt * (1.0f - buoyancy);
    }
    const float max_speed = prop(a, swimming ? "WaterSpeed" : "AirSpeed").as_float();
    const float speed = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    if (max_speed > 0 && speed > max_speed)
        for (float& v : vel) v *= max_speed / speed;
    Vec3 loc = vec_of(prop(a, "Location"));
    modify_velocity(a, dt, old_vel, loc, vel);
    Vec3 delta{vel[0] * dt, vel[1] * dt, vel[2] * dt};
    if (prop(a, "bCollideWorld").as_bool()) {
        const float radius = prop(a, "CollisionRadius").as_float(), height = prop(a, "CollisionHeight").as_float();
        // The cylinder's leading edge, at its middle, top and bottom.
        auto blocked = [&](const Vec3& d, float& time, Vec3& normal) {
            const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (len < 0.001f) return false;
            const float hl = std::hypot(d[0], d[1]);
            const Vec3 lead{hl > 0.001f ? d[0] / hl * radius : 0.0f, hl > 0.001f ? d[1] / hl * radius : 0.0f,
                            d[2] > 0 ? height : (d[2] < 0 ? -height : 0.0f)};
            bool any = false;
            time = 2;
            for (float dz : {0.0f, height * 0.9f, -height * 0.9f}) {
                const Vec3 from{loc[0], loc[1], loc[2] + dz};
                const Vec3 to{loc[0] + d[0] + lead[0], loc[1] + d[1] + lead[1], loc[2] + dz + d[2] + (dz == 0 ? lead[2] : 0.0f)};
                if (auto h = trace(from, to); h && h->time < time) {
                    time = h->time;
                    normal = h->normal;
                    any = true;
                }
            }
            return any;
        };
        float time = 2;
        Vec3 n{};
        if (blocked(delta, time, n)) {
            // Slide: lose the part of the move (and of the velocity) into it.
            const float into = delta[0] * n[0] + delta[1] * n[1] + delta[2] * n[2];
            if (into < 0)
                for (std::size_t k = 0; k < 3; ++k) delta[k] -= n[k] * into;
            const float vin = vel[0] * n[0] + vel[1] * n[1] + vel[2] * n[2];
            if (vin < 0)
                for (std::size_t k = 0; k < 3; ++k) vel[k] -= n[k] * vin;
            float t2 = 2;
            Vec3 n2{};
            if (blocked(delta, t2, n2)) delta = {0, 0, 0};
        }
    }
    Value& lv = prop(a, "Location");
    for (std::size_t k = 0; k < 3 && k < lv.elems.size(); ++k) lv.elems[k] = Value::flt(loc[k] + delta[k]);
    Value& vv = prop(a, "Velocity");
    for (std::size_t k = 0; k < 3 && k < vv.elems.size(); ++k) vv.elems[k] = Value::flt(vel[k]);
}

// PHYS_Trailer, as KW's AActor::physTrailer (Engine.dll 0x1047eba0): nothing
// happens while the actor has a Base (a charged spell held on the wand-tip
// bone keeps the rotation its own script gives it). A sprite only moves onto
// its owner (plus PrePivot with bTrailerPrePivot) and keeps its rotation.
// Anything else moves onto its owner and, unless bTrailerAllowRotation, turns:
// to the owner's Rotation with bTrailerSameRotation, otherwise straight up
// while the owner moves and away from its Velocity when it stands still.
void World::trail_owner(Object* a) {
    Object* owner = prop(a, "Owner").o;
    if (!owner || prop(a, "Base").o) return;
    Value& loc = prop(a, "Location");
    const Value& to = prop(owner, "Location");
    constexpr int kDrawSprite = 1;
    const bool sprite = prop(a, "DrawType").as_int() == kDrawSprite;
    std::array<float, 3> pre{};
    if (sprite && prop(a, "bTrailerPrePivot").as_bool()) pre = vec_of(prop(a, "PrePivot"));
    for (std::size_t k = 0; k < 3 && k < loc.elems.size() && k < to.elems.size(); ++k)
        loc.elems[k] = Value::flt(to.elems[k].as_float() + pre[k]);
    if (sprite || prop(a, "bTrailerAllowRotation").as_bool()) return;
    if (prop(a, "bTrailerSameRotation").as_bool()) {
        prop(a, "Rotation") = prop(owner, "Rotation");
        return;
    }
    const unreal::Vec3 v = vec_of(prop(owner, "Velocity"));
    std::array<int, 3> r{16384, 0, 0};
    if (v[0] != 0 || v[1] != 0 || v[2] != 0) {
        const float to_rot = 32768.0f / 3.14159265358979f;
        r = {static_cast<int>(std::atan2(-v[2], std::sqrt(v[0] * v[0] + v[1] * v[1])) * to_rot) & 0xffff,
             static_cast<int>(std::atan2(-v[1], -v[0]) * to_rot) & 0xffff, 0};
    }
    Value& rot = prop(a, "Rotation");
    for (std::size_t k = 0; k < 3 && k < rot.elems.size(); ++k) rot.elems[k] = Value::integer(r[k]);
}

// KW's spline paths (PHYS_Interpolating with an InterpolationManager): the
// manager's Owner rides a cubic Bezier from Last to Dest, KWInterpolation-
// Points whose StartControlPoint and EndControlPoint are the leaving and
// arriving handles (the map's PathDist is exactly that curve's length).
// It moves at the owner's IPSpeed (set by script, KWPawn.SplineTick, each
// tick) or PhysRate, waits out RemainingPause, and at each point sends
// Dest.KWInterpolateEnd, which picks the next point or ends the path.
void World::follow_spline(Object* manager, float dt) {
    Object* owner = prop(manager, "Owner").o;
    Object* dest = prop(manager, "Dest").o;
    static const bool log = std::getenv("LAPIFORS_SPLINE_LOG") != nullptr;
    if (log && owner && dest)
        std::fprintf(stderr, "spline: %s -> %s alpha %.3f speed %.1f physics %d pause %.2f\n", rt.describe(Value::object(owner)).c_str(),
                     rt.describe(Value::object(dest)).c_str(), prop(manager, "PhysAlpha").as_float(), prop(owner, "IPSpeed").as_float(),
                     static_cast<int>(prop(owner, "Physics").as_int()), prop(manager, "RemainingPause").as_float());
    if (!owner || !dest || prop(owner, "bDeleteMe").as_bool() || prop(owner, "Physics").as_int() != kPhysInterpolating) return;
    Value& pause = prop(manager, "RemainingPause");
    if (pause.as_float() > 0) {
        pause = Value::flt(std::max(0.0f, pause.as_float() - dt));
        return;
    }
    Object* last = prop(manager, "Last").o;
    const float length = std::max(1.0f, prop(dest, "PathDist").as_float());
    float speed = prop(owner, "IPSpeed").as_float();
    if (speed <= 0) speed = prop(manager, "PhysRate").as_float() * length;
    float alpha = prop(manager, "PhysAlpha").as_float() + speed * dt / length;
    const bool arrived = alpha >= 1.0f;
    alpha = std::min(alpha, 1.0f);
    prop(manager, "PhysAlpha") = Value::flt(alpha);
    const unreal::Vec3 p1 = vec_of(prop(dest, "Location"));
    unreal::Vec3 at = p1, dir{};
    if (last && last != dest) {
        const unreal::Vec3 p0 = vec_of(prop(last, "Location"));
        const unreal::Vec3 s = vec_of(prop(last, "StartControlPoint")), e = vec_of(prop(dest, "EndControlPoint"));
        const unreal::Vec3 c0{p0[0] + s[0], p0[1] + s[1], p0[2] + s[2]}, c1{p1[0] + e[0], p1[1] + e[1], p1[2] + e[2]};
        const float t = alpha, u = 1 - t;
        for (int i = 0; i < 3; ++i) {
            at[i] = u * u * u * p0[i] + 3 * u * u * t * c0[i] + 3 * u * t * t * c1[i] + t * t * t * p1[i];
            dir[i] = 3 * u * u * (c0[i] - p0[i]) + 6 * u * t * (c1[i] - c0[i]) + 3 * t * t * (p1[i] - c1[i]);
        }
    }
    Value& loc = prop(owner, "Location");
    const unreal::Vec3 before = vec_of(loc);
    for (std::size_t i = 0; i < 3 && i < loc.elems.size(); ++i) loc.elems[i].f = at[i];
    if (dt > 0) {
        Value& vel = prop(owner, "Velocity");
        for (std::size_t i = 0; i < 3 && i < vel.elems.size(); ++i) vel.elems[i].f = (at[i] - before[i]) / dt;
    }
    // Face along the path unless told not to (FollowSpline without Align).
    const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1]);
    if (!prop(owner, "bInterpolating_IgnoreRot").as_bool() && (dl > 0.001f || std::fabs(dir[2]) > 0.001f)) {
        Value& rot = prop(owner, "Rotation");
        if (rot.elems.size() >= 2) {
            constexpr float k = 32768.0f / 3.14159265f;
            rot.elems[0] = Value::integer(static_cast<int>(std::atan2(dir[2], dl) * k) & 0xFFFF);
            rot.elems[1] = Value::integer(static_cast<int>(std::atan2(dir[1], dir[0]) * k) & 0xFFFF);
        }
    }
    update_zone(owner);
    if (!arrived) return;
    prop(manager, "PhysAlpha") = Value::flt(0);
    rt.call(dest, "KWInterpolateEnd", {Value::object(manager), Value::boolean(true)});
}

}  // namespace lapifors::vm
