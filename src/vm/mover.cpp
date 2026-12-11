// Movers: Engine.Mover and its subclasses (doors, lifts, moving crates).
//
// The game's script does the deciding (Mover.uc's states open and close a
// door when it is bumped or triggered); the engine's part, done here, is
// Unreal's PHYS_MovingBrush: moving the mover between its keyframes
// (InterpolateTo sets OldPos, KeyNum, PhysAlpha and PhysRate; the move ends
// with the KeyFrameReached event), blocking and pushing the actors it runs
// into (EncroachingOn decides whether it stops or turns back), carrying the
// actors standing on it, and FinishInterpolation, the latent wait in the
// mover's state code.
//
// A mover collides by its static mesh's triangles, kept in the mesh's own
// space and placed where the mover is for each trace.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include "render/types.h"
#include "unreal/static_mesh.h"
#include "vm/world.h"

namespace lapifors::vm {

namespace {

using unreal::Vec3;

constexpr std::uint8_t kPhysMovingBrush = 8;
constexpr int kDrawStaticMesh = 8;
constexpr int kNumKeys = 24;  // KeyPos[24] in this game's Mover
constexpr float kRotToRad = 3.14159265358979f / 32768.0f;
constexpr double kUntilInterpolationEnds = 1e300;  // sleep_until while in FinishInterpolation

Vec3 vec_of(const Value& v) {
    Vec3 out{};
    for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
    return out;
}

void set_vec(Value& v, const Vec3& x) {
    if (v.elems.size() < 3) return;
    for (std::size_t i = 0; i < 3; ++i) v.elems[i] = Value::flt(x[i]);
}

Vec3 add(const Vec3& a, const Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 scale(const Vec3& a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }
float dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float length(const Vec3& a) { return std::sqrt(dot(a, a)); }

bool debug_log() {
    static const bool on = std::getenv("LAPIFORS_MOVER_LOG") != nullptr;
    return on;
}

}  // namespace

struct World::MoverShape {
    const Object* mesh = nullptr;
    Vec3 scale{};
    unreal::TriangleCollision tris;  // in the mover's space, scaled
    Vec3 lo{}, hi{};                 // their bounds
    float radius = 0;                // farthest point from the mover's origin
};

// Where a mover is: its location and the axes of its rotation.
struct World::MoverPose {
    Vec3 location{};
    Vec3 x{}, y{}, z{};
    Vec3 to_local(const Vec3& p) const {
        const Vec3 d = sub(p, location);
        return {dot(d, x), dot(d, y), dot(d, z)};
    }
    Vec3 local_direction(const Vec3& d) const { return {dot(d, x), dot(d, y), dot(d, z)}; }
    Vec3 to_world(const Vec3& l) const { return add(location, world_direction(l)); }
    Vec3 world_direction(const Vec3& l) const { return add(add(scale(x, l[0]), scale(y, l[1])), scale(z, l[2])); }
};

bool World::is_mover(const Object* o) const {
    if (!mover_class_) mover_class_ = rt.find_class("Engine", "Mover");
    return o && mover_class_ && o->is_a(mover_class_);
}

World::MoverPose World::mover_pose(const Object* m) const {
    Object* o = const_cast<Object*>(m);
    MoverPose p;
    p.location = vec_of(rt.prop(o, "Location"));
    const Value& r = rt.prop(o, "Rotation");
    std::array<float, 3> rot{};
    for (std::size_t i = 0; i < 3 && i < r.elems.size(); ++i) rot[i] = static_cast<float>(r.elems[i].as_int()) * kRotToRad;
    const render::Mat4 t = render::unreal_transform({0, 0, 0}, rot, {1, 1, 1});
    for (std::size_t i = 0; i < 3; ++i) {
        p.x[i] = t.m[0 + i];
        p.y[i] = t.m[4 + i];
        p.z[i] = t.m[8 + i];
    }
    return p;
}

// The mover's static mesh as collision triangles in its own space (cached;
// rebuilt if its mesh or scale changes). nullptr when it has none.
const World::MoverShape* World::mover_shape(const Object* m) const {
    // Asked for every mover on every trace: properties read by slot.
    const CollisionProps c = collision_props(const_cast<Object*>(m));
    if (c.i(c.DrawType) != kDrawStaticMesh) return nullptr;
    const Object* mesh = c.obj(c.StaticMesh);
    if (!mesh || !mesh->source) return nullptr;
    const Value* scale3d = c.v(c.DrawScale3D);
    Vec3 s = scale3d ? vec_of(*scale3d) : Vec3{};
    if (s == Vec3{0, 0, 0}) s = {1, 1, 1};
    const float draw_scale = c.f(c.DrawScale);
    for (float& c : s) c *= draw_scale;
    auto& slot = mover_shapes_[m];
    if (slot && slot->mesh == mesh && slot->scale == s) return slot->tris.size() ? slot.get() : nullptr;
    slot = std::make_shared<MoverShape>();
    slot->mesh = mesh;
    slot->scale = s;
    std::string error;
    auto sm = unreal::read_static_mesh(*mesh->source.pkg, mesh->source.ref, error);
    if (!sm) return nullptr;
    bool first = true;
    auto point = [&](std::size_t i) {
        const auto& v = sm->vertices[i].position;
        const Vec3 p{v[0] * s[0], v[1] * s[1], v[2] * s[2]};
        for (std::size_t k = 0; k < 3; ++k) {
            slot->lo[k] = first ? p[k] : std::min(slot->lo[k], p[k]);
            slot->hi[k] = first ? p[k] : std::max(slot->hi[k], p[k]);
        }
        first = false;
        slot->radius = std::max(slot->radius, length(p));
        return p;
    };
    for (const auto& sec : sm->sections) {
        for (std::size_t k = 0; k < sec.num_primitives; ++k) {
            const std::size_t base = sec.is_strip ? sec.first_index + k : sec.first_index + 3 * k;
            if (base + 2 >= sm->indices.size()) break;
            const std::size_t i0 = sm->indices[base], i1 = sm->indices[base + 1], i2 = sm->indices[base + 2];
            if (i0 >= sm->vertices.size() || i1 >= sm->vertices.size() || i2 >= sm->vertices.size()) continue;
            slot->tris.add(point(i0), point(i1), point(i2));
        }
    }
    slot->tris.build(128);
    return slot->tris.size() ? slot.get() : nullptr;
}

std::optional<unreal::BspHit> World::trace(const Vec3& start, const Vec3& end, Object** hit_actor) const {
    if (hit_actor) *hit_actor = nullptr;
    auto hit = trace_level(start, end);
    const Vec3 dir = sub(end, start);
    const float len2 = dot(dir, dir);
    for (Object* m : movers_) {
        const CollisionProps c = collision_props(m);
        if (c.b(c.DeleteMe) || !c.b(c.CollideActors)) continue;
        if (!c.b(c.BlockActors) && !c.b(c.BlockPlayers)) continue;
        const MoverShape* shape = mover_shape(m);
        if (!shape) continue;
        // Skip movers whose bounding sphere the segment misses.
        const Value* where = c.v(c.Location);
        const Vec3 at = where ? vec_of(*where) : Vec3{};
        float t = len2 > 0 ? dot(sub(at, start), dir) / len2 : 0;
        t = std::clamp(t, 0.0f, 1.0f);
        const Vec3 nearest = add(start, scale(dir, t));
        if (length(sub(nearest, at)) > shape->radius + 1) continue;
        const MoverPose pose = mover_pose(m);
        auto h = shape->tris.line_trace(pose.to_local(start), pose.to_local(end));
        if (!h || (hit && h->time >= hit->time)) continue;
        h->location = pose.to_world(h->location);
        h->normal = pose.world_direction(h->normal);
        hit = h;
        if (hit_actor) *hit_actor = m;
    }
    return hit;
}

// Whether a mover placed at `pose` cuts into another actor's collision
// cylinder: line probes through the cylinder (its axis and spokes out to its
// rim at several heights) against the mover's triangles.
bool World::encroaches(const MoverShape& shape, const MoverPose& pose, Object* other) const {
    // An actor only touching the mover's surface (a pawn pressed against a
    // sliding door) is not cut into: the probes stop a little inside its rim.
    return encroaches_at(shape, pose, vec_of(rt.prop(other, "Location")), rt.prop(other, "CollisionRadius").as_float() - 2.0f,
                         rt.prop(other, "CollisionHeight").as_float());
}

bool World::encroaches_at(const MoverShape& shape, const MoverPose& pose, const Vec3& c, float r, float h) const {
    if (r <= 0 || h <= 0) return false;
    if (length(sub(c, pose.location)) > shape.radius + r + h) return false;
    auto hits = [&](const Vec3& a, const Vec3& b) { return shape.tris.line_trace(pose.to_local(a), pose.to_local(b)).has_value(); };
    // Slack at the ends so that standing on (or under) the mover is not cutting into it.
    if (hits({c[0], c[1], c[2] - h * 0.95f}, {c[0], c[1], c[2] + h * 0.95f})) return true;
    constexpr int kSpokes = 16;
    for (float dz : {-0.9f, -0.45f, 0.0f, 0.45f, 0.9f}) {
        const Vec3 centre{c[0], c[1], c[2] + h * dz};
        for (int i = 0; i < kSpokes; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) / kSpokes;
            if (hits(centre, {centre[0] + r * std::cos(a), centre[1] + r * std::sin(a), centre[2]})) return true;
        }
    }
    return false;
}

// Whether a walker's cylinder at `to` would cut into a blocking mover it
// does not cut into at `from`. Walking probes one line ahead at a few
// heights, which can let a cylinder's side slip into a door's edge; Unreal
// sweeps the whole cylinder, so a walker never ends up inside a mover (and
// a door then never flaps open and shut against it).
bool World::walk_into_mover(Object* walker, const Vec3& from, const Vec3& to) const {
    const float r = rt.prop(walker, "CollisionRadius").as_float() - 2.0f;
    const float h = rt.prop(walker, "CollisionHeight").as_float();
    for (Object* m : movers_) {
        const CollisionProps c = collision_props(m);
        if (c.b(c.DeleteMe) || !c.b(c.CollideActors)) continue;
        if (!c.b(c.BlockActors) && !c.b(c.BlockPlayers)) continue;
        const MoverShape* shape = mover_shape(m);
        if (!shape) continue;
        // Too far off to cut into the walker at either place.
        const Value* where = c.v(c.Location);
        const Vec3 at = where ? vec_of(*where) : Vec3{};
        const float reach = shape->radius + std::max(r, 0.0f) + h;
        if (length(sub(from, at)) > reach && length(sub(to, at)) > reach) continue;
        const MoverPose pose = mover_pose(m);
        if (encroaches_at(*shape, pose, to, r, h) && !encroaches_at(*shape, pose, from, r, h)) return true;
    }
    return false;
}

// Moves a mover to a new place, as Unreal's MoveActor does for an encroacher:
// actors it would cut into are pushed along with it where they can go; one
// that cannot be pushed out of the way is offered to the mover's
// EncroachingOn, and when that says so the move does not happen. Actors
// based on the mover ride along. Returns whether the mover moved.
bool World::move_mover(Object* m, const Vec3& location, const Value& rotation) {
    const MoverPose before = mover_pose(m);
    Value& loc = prop(m, "Location");
    Value& rot = prop(m, "Rotation");
    const Value old_loc = loc, old_rot = rot;
    set_vec(loc, location);
    if (rotation.elems.size() == rot.elems.size()) rot = rotation;
    const MoverPose after = mover_pose(m);
    auto carried = [&](const Vec3& p) { return after.to_world(before.to_local(p)); };
    const MoverShape* shape = mover_shape(m);
    if (shape && prop(m, "bCollideActors").as_bool() && (prop(m, "bBlockActors").as_bool() || prop(m, "bBlockPlayers").as_bool())) {
        for (Object* o : std::vector<Object*>(actors)) {
            if (o == m || is_mover(o) || prop(o, "bDeleteMe").as_bool() || !prop(o, "bCollideActors").as_bool()) continue;
            if (!prop(o, "bBlockActors").as_bool() && !prop(o, "bBlockPlayers").as_bool()) continue;
            if (!collides_as_cylinder(o) || prop(o, "Base").o == m) continue;
            if (!encroaches(*shape, after, o)) continue;
            // Push it the way the mover's surface moves where it stands, a
            // little further, if the level leaves room.
            const Vec3 ol = vec_of(prop(o, "Location"));
            const Vec3 d = sub(carried(ol), ol);
            const float dl = length(d);
            if (prop(o, "bCollideWorld").as_bool() && dl > 0.001f) {
                const Vec3 dir = scale(d, 1.0f / dl);
                const Vec3 dest = add(ol, add(d, dir));
                const float r = prop(o, "CollisionRadius").as_float();
                if (!trace_level(ol, add(dest, scale(dir, r)))) set_vec(prop(o, "Location"), dest);
            }
            if (!encroaches(*shape, after, o)) continue;
            if (debug_log())
                std::fprintf(stderr, "mover: %s (key %d, alpha %.2f) encroaches on %s at (%.0f,%.0f,%.0f)\n",
                             rt.describe(Value::object(m)).c_str(), prop(m, "KeyNum").as_int(), prop(m, "PhysAlpha").as_float(),
                             rt.describe(Value::object(o)).c_str(), ol[0], ol[1], ol[2]);
            if (rt.call(m, "EncroachingOn", {Value::object(o)}).as_bool()) {
                prop(m, "Location") = old_loc;
                prop(m, "Rotation") = old_rot;
                return false;
            }
            rt.call(o, "EncroachedBy", {Value::object(m)});
        }
    }
    for (Object* o : std::vector<Object*>(actors))
        if (o != m && prop(o, "Base").o == m && !prop(o, "bDeleteMe").as_bool())
            set_vec(prop(o, "Location"), carried(vec_of(prop(o, "Location"))));
    return true;
}

// PHYS_MovingBrush for every mover that is interpolating.
void World::tick_movers(float dt) {
    movers_.clear();
    for (Object* a : actors)
        if (is_mover(a) && !prop(a, "bDeleteMe").as_bool()) movers_.push_back(a);
    if (dt <= 0) return;
    for (Object* m : std::vector<Object*>(movers_)) {
        if (prop(m, "bDeleteMe").as_bool() || prop(m, "Physics").as_int() != kPhysMovingBrush) continue;
        const Vec3 start = vec_of(prop(m, "Location"));
        float remaining = dt;
        for (int step = 0; step < kNumKeys && remaining > 0 && prop(m, "bInterpolating").as_bool(); ++step) {
            const float alpha0 = prop(m, "PhysAlpha").as_float();
            float alpha = alpha0 + remaining * prop(m, "PhysRate").as_float();
            if (alpha > 1.0f) {
                remaining *= (alpha - 1.0f) / (alpha - alpha0);
                alpha = 1.0f;
            } else {
                remaining = 0;
            }
            // MV_MoveByTime moves linearly, MV_GlideByTime eases in and out;
            // MV_SpringByTime (this game's own, native) also wobbles about the
            // end, here as a fading sine of MoverFluctuations half-waves.
            const int glide = prop(m, "MoverGlideType").as_int();
            float t = alpha;
            if (glide >= 1) t = 3.0f * alpha * alpha - 2.0f * alpha * alpha * alpha;
            if (glide == 2) {
                const float amplitude = prop(m, "MoverMaxAmplitude").as_float() / 100.0f;
                const float waves = static_cast<float>(std::max(1, prop(m, "MoverFluctuations").as_int()));
                t += amplitude * std::sin(3.14159265f * waves * alpha) * alpha * alpha;
            }
            const int key = std::clamp(prop(m, "KeyNum").as_int(), 0, kNumKeys - 1);
            Property* key_pos = find_prop(m->cls, intern("KeyPos"));
            Property* key_rot = find_prop(m->cls, intern("KeyRot"));
            if (!key_pos || !key_rot) break;
            const Vec3 old_pos = vec_of(prop(m, "OldPos"));
            const Vec3 goal = add(vec_of(prop(m, "BasePos")), vec_of(rt.property_ref(m, *key_pos, key)));
            const Vec3 to = add(old_pos, scale(sub(goal, old_pos), t));
            Value rotation = prop(m, "Rotation");
            const Value& old_rot = prop(m, "OldRot");
            const Value& base_rot = prop(m, "BaseRot");
            const Value& kr = rt.property_ref(m, *key_rot, key);
            const bool shortest = prop(m, "bUseShortestRotation").as_bool();
            for (std::size_t i = 0; i < 3 && i < rotation.elems.size() && i < old_rot.elems.size() && i < base_rot.elems.size() &&
                                    i < kr.elems.size();
                 ++i) {
                const int from = old_rot.elems[i].as_int();
                int delta = base_rot.elems[i].as_int() + kr.elems[i].as_int() - from;
                if (shortest) delta = static_cast<std::int16_t>(static_cast<std::uint16_t>(delta & 0xFFFF));
                rotation.elems[i] = Value::integer(from + static_cast<int>(std::lround(static_cast<float>(delta) * t)));
            }
            if (!move_mover(m, to, rotation)) break;
            prop(m, "PhysAlpha") = Value::flt(alpha);
            if (alpha >= 1.0f) {
                prop(m, "bInterpolating") = Value::boolean(false);
                if (debug_log()) std::fprintf(stderr, "mover: %s reached key %d\n", rt.describe(Value::object(m)).c_str(), key);
                rt.call(m, "KeyFrameReached", {});
            }
        }
        set_vec(prop(m, "Velocity"), scale(sub(vec_of(prop(m, "Location")), start), 1.0f / dt));
    }
    // State code waiting in FinishInterpolation goes on once the move is over.
    std::erase_if(waiting_interpolation_, [&](Object* m) {
        if (!prop(m, "bDeleteMe").as_bool() && prop(m, "bInterpolating").as_bool()) return false;
        if (m->sleep_until >= kUntilInterpolationEnds) m->sleep_until = 0;
        return true;
    });
}

void World::wait_for_interpolation(Object* m) {
    if (!m || !prop(m, "bInterpolating").as_bool()) return;
    m->sleep_until = kUntilInterpolationEnds;
    waiting_interpolation_.insert(m);
}

bool World::mover_bounds(Object* m, Vec3& min, Vec3& max) const {
    const MoverShape* shape = m ? mover_shape(m) : nullptr;
    if (!shape) return false;
    const MoverPose pose = mover_pose(m);
    for (int i = 0; i < 8; ++i) {
        const Vec3 corner = pose.to_world({(i & 1) ? shape->hi[0] : shape->lo[0], (i & 2) ? shape->hi[1] : shape->lo[1],
                                           (i & 4) ? shape->hi[2] : shape->lo[2]});
        for (std::size_t k = 0; k < 3; ++k) {
            min[k] = i == 0 ? corner[k] : std::min(min[k], corner[k]);
            max[k] = i == 0 ? corner[k] : std::max(max[k], corner[k]);
        }
    }
    return true;
}

// A walking actor stands on what its floor trace hit: a mover becomes its
// Base (Attach and Detach tell the mover, as StandOpenTimed doors need);
// stepping off a mover clears it. Other bases are left alone.
void World::set_floor_base(Object* pawn, Object* floor_actor) {
    Object* current = prop(pawn, "Base").o;
    Object* want = is_mover(floor_actor) ? floor_actor : nullptr;
    if (want == current || (!want && !is_mover(current))) return;
    if (current) rt.call(current, "Detach", {Value::object(pawn)});
    prop(pawn, "Base") = Value::object(want);
    if (want) rt.call(want, "Attach", {Value::object(pawn)});
    rt.call(pawn, "BaseChange", {});
}

}  // namespace lapifors::vm
