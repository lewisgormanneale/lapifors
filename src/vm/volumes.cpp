// Volumes and zones, as Unreal's AActor::SetZone and AVolume::Encompasses:
// each actor is in the highest-priority PhysicsVolume whose brush holds its
// location (else the level's default one), a pawn's head has a volume of its
// own, and every actor is in the BSP zone its location falls in. Moving into
// another volume or zone sends the engine's events; volumes touch actors by
// their brush's shape.

#include "vm/world.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "platform/text.h"
#include "render/types.h"
#include "unreal/bsp_trace.h"

namespace lapifors::vm {

namespace {

using Vec3 = unreal::Vec3;

Vec3 vec_of(const Value& v) {
    Vec3 out{};
    for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
    return out;
}

// A brush's FScale (Scale, SheerRate, SheerAxis): its Scale, 1 where unset.
Vec3 brush_scale(const Value& s) {
    Vec3 out{1, 1, 1};
    if (s.type != ValueType::Struct || s.elems.empty()) return out;
    const Vec3 v = vec_of(s.elems[0]);
    for (std::size_t k = 0; k < 3; ++k)
        if (v[k] != 0) out[k] = v[k];
    return out;
}

bool log_on() {
    static const bool on = std::getenv("LAPIFORS_VOLUME_LOG") != nullptr;
    return on;
}

}  // namespace

struct World::VolumeShape {
    std::shared_ptr<const unreal::Model> model;
    Vec3 lo{}, hi{};  // the model's points' bounds, in the brush's own space
};

const World::VolumeShape* World::volume_shape(Object* v) {
    if (!volume_class_) volume_class_ = rt.find_class("Engine", "Volume");
    if (!v || !volume_class_ || !v->is_a(volume_class_)) return nullptr;
    Object* brush = prop(v, "Brush").o;
    if (!brush || !brush->source) return nullptr;
    auto it = volume_shapes_.find(brush);
    if (it == volume_shapes_.end()) {
        std::shared_ptr<VolumeShape> shape;
        std::string error;
        if (auto m = unreal::read_model(*brush->source.pkg, brush->source.ref, error); m && !m->nodes.empty()) {
            shape = std::make_shared<VolumeShape>();
            shape->lo = {1e30f, 1e30f, 1e30f};
            shape->hi = {-1e30f, -1e30f, -1e30f};
            for (const Vec3& p : m->points)
                for (std::size_t k = 0; k < 3; ++k) {
                    shape->lo[k] = std::min(shape->lo[k], p[k]);
                    shape->hi[k] = std::max(shape->hi[k], p[k]);
                }
            shape->model = std::make_shared<const unreal::Model>(std::move(*m));
        }
        it = volume_shapes_.emplace(brush, std::move(shape)).first;
    }
    return it->second.get();
}

// A world point (or direction) in a volume's brush space. The brush's own
// space is the world's moved by Location, turned by Rotation and scaled by
// MainScale and PostScale, about PrePivot (Unreal's ABrush::ToLocal).
Vec3 World::volume_local(Object* v, const Vec3& p, bool direction) {
    constexpr float kRotToRad = 2.0f * 3.14159265f / 65536.0f;
    const Value& r = prop(v, "Rotation");
    std::array<float, 3> rot{};
    for (std::size_t i = 0; i < 3 && i < r.elems.size(); ++i) rot[i] = static_cast<float>(r.elems[i].as_int()) * kRotToRad;
    const Vec3 loc = direction ? Vec3{} : vec_of(prop(v, "Location"));
    const Vec3 post = brush_scale(prop(v, "PostScale")), main = brush_scale(prop(v, "MainScale"));
    const Vec3 pivot = direction ? Vec3{} : vec_of(prop(v, "PrePivot"));
    const Vec3 d{(p[0] - loc[0]) / post[0], (p[1] - loc[1]) / post[1], (p[2] - loc[2]) / post[2]};
    Vec3 local = d;
    if (rot[0] != 0 || rot[1] != 0 || rot[2] != 0) {
        const render::Mat4 t = render::unreal_transform({0, 0, 0}, rot, {1, 1, 1});
        for (std::size_t k = 0; k < 3; ++k) local[k] = t.m[4 * k] * d[0] + t.m[4 * k + 1] * d[1] + t.m[4 * k + 2] * d[2];
    }
    for (std::size_t k = 0; k < 3; ++k) local[k] = local[k] / main[k] + pivot[k];
    return local;
}

// Whether a point is inside a volume's brush.
bool World::volume_contains(Object* v, const Vec3& p) {
    const VolumeShape* shape = volume_shape(v);
    if (!shape) return false;
    const Vec3 local = volume_local(v, p);
    for (std::size_t k = 0; k < 3; ++k)
        if (local[k] < shape->lo[k] - 0.5f || local[k] > shape->hi[k] + 0.5f) return false;
    return unreal::bsp_point_solid(*shape->model, local);
}

// Where a segment enters a volume's brush (0..1 along it; 0 when it starts
// inside), for TraceActors.
bool World::volume_line(Object* v, const Vec3& start, const Vec3& end, float& time, Vec3& normal) {
    const VolumeShape* shape = volume_shape(v);
    if (!shape) return false;
    const Vec3 a = volume_local(v, start), b = volume_local(v, end);
    for (std::size_t k = 0; k < 3; ++k)
        if (std::max(a[k], b[k]) < shape->lo[k] - 0.5f || std::min(a[k], b[k]) > shape->hi[k] + 0.5f) return false;
    if (unreal::bsp_point_solid(*shape->model, a)) {
        time = 0;
        const Vec3 d{start[0] - end[0], start[1] - end[1], start[2] - end[2]};
        const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        normal = len > 0 ? Vec3{d[0] / len, d[1] / len, d[2] / len} : Vec3{0, 0, 1};
        return true;
    }
    const auto hit = unreal::bsp_line_trace(*shape->model, a, b);
    if (!hit) return false;
    time = hit->time;
    // The brush's normal back in the world (rotation only; brush scales are
    // nearly always uniform).
    constexpr float kRotToRad = 2.0f * 3.14159265f / 65536.0f;
    const Value& r = prop(v, "Rotation");
    std::array<float, 3> rot{};
    for (std::size_t i = 0; i < 3 && i < r.elems.size(); ++i) rot[i] = static_cast<float>(r.elems[i].as_int()) * kRotToRad;
    normal = render::transform_direction(render::unreal_transform({0, 0, 0}, rot, {1, 1, 1}), hit->normal);
    return true;
}

// Whether an actor's collision cylinder reaches into a volume: its middle,
// top, bottom or the four sides of its middle (Unreal tests the brush against
// the cylinder's box).
bool World::volume_overlaps(Object* v, Object* a) {
    const Vec3 l = vec_of(prop(a, "Location"));
    const float r = prop(a, "CollisionRadius").as_float(), h = prop(a, "CollisionHeight").as_float();
    const Vec3 points[7] = {l, {l[0], l[1], l[2] + h}, {l[0], l[1], l[2] - h}, {l[0] + r, l[1], l[2]},
                            {l[0] - r, l[1], l[2]}, {l[0], l[1] + r, l[2]}, {l[0], l[1] - r, l[2]}};
    for (const Vec3& p : points)
        if (volume_contains(v, p)) return true;
    return false;
}

// The PhysicsVolume at a point: the highest Priority one holding it, else
// the level's default (Unreal's ULevel::GetPhysicsVolume).
Object* World::physics_volume_at(const Vec3& p) {
    // The default volume is below every placed one (the engine gives it
    // Priority -1000000 when it makes it); among placed ones the higher
    // Priority wins, the first found on a tie.
    Object* best = nullptr;
    int best_priority = 0;
    for (Object* v : physics_volumes_) {
        if (prop(v, "bDeleteMe").as_bool()) continue;
        const int priority = prop(v, "Priority").as_int();
        if (best && priority <= best_priority) continue;
        if (volume_contains(v, p)) {
            best = v;
            best_priority = priority;
        }
    }
    return best ? best : default_physics_volume();
}

// The zone (a ZoneInfo, else the LevelInfo) a point lies in: the BSP leaf's.
Object* World::zone_at(const Vec3& p) {
    if (!model || model->nodes.empty() || !level_pkg_) return level;
    std::int32_t node = 0;
    for (std::size_t steps = 0; steps <= model->nodes.size(); ++steps) {
        if (node < 0 || static_cast<std::size_t>(node) >= model->nodes.size()) break;
        const unreal::BspNode& n = model->nodes[static_cast<std::size_t>(node)];
        const bool front = n.plane[0] * p[0] + n.plane[1] * p[1] + n.plane[2] * p[2] - n.plane[3] >= 0;
        const std::int32_t next = front ? n.front : n.back;
        if (next < 0) {
            const std::int32_t leaf = n.leaf[front ? 1 : 0];
            const std::size_t zone = leaf >= 0 && static_cast<std::size_t>(leaf) < model->leaves.size()
                                         ? static_cast<std::size_t>(model->leaves[static_cast<std::size_t>(leaf)].zone)
                                         : n.zone[front ? 1 : 0];
            if (zone < model->zones.size() && model->zones[zone].actor > 0)
                if (Object* z = rt.object_for(*level_pkg_, model->zones[zone].actor); z && !prop(z, "bDeleteMe").as_bool()) return z;
            return level;
        }
        node = next;
    }
    return level;
}

// Unreal's SetZone: the actor's PhysicsVolume, a pawn's HeadVolume, and its
// zone, with the events for each change unless `quiet` (level start).
void World::update_zone(Object* a, bool quiet) {
    if (prop(a, "bDeleteMe").as_bool()) return;
    if (!volume_class_) volume_class_ = rt.find_class("Engine", "Volume");
    if (volume_class_ && a->is_a(volume_class_)) return;
    if (!pawn_class_) pawn_class_ = rt.find_class("Engine", "Pawn");
    const bool pawn = pawn_class_ && a->is_a(pawn_class_);
    const Vec3 loc = vec_of(prop(a, "Location"));
    if (a->cls->find_property(intern("PhysicsVolume"))) {
        Object* now = physics_volume_at(loc);
        Value& cur = prop(a, "PhysicsVolume");
        Object* old = cur.o;
        if (now && now != old) {
            if (log_on() && !quiet)
                std::fprintf(stderr, "volume: %s leaves %s for %s\n", rt.describe(Value::object(a)).c_str(),
                             rt.describe(Value::object(old)).c_str(), rt.describe(Value::object(now)).c_str());
            if (quiet || !old) {
                cur = Value::object(now);
            } else if (pawn) {
                rt.call(old, "PawnLeavingVolume", {Value::object(a)});
                Object* controller = prop(a, "Controller").o;
                const bool handled = controller && !prop(controller, "bDeleteMe").as_bool() &&
                                     rt.call(controller, "NotifyPhysicsVolumeChange", {Value::object(now)}).as_bool();
                if (!handled && !prop(a, "bDeleteMe").as_bool()) rt.call(a, "PhysicsVolumeChange", {Value::object(now)});
                prop(a, "PhysicsVolume") = Value::object(now);
                if (!prop(a, "bDeleteMe").as_bool()) rt.call(now, "PawnEnteredVolume", {Value::object(a)});
            } else {
                rt.call(old, "ActorLeavingVolume", {Value::object(a)});
                if (!prop(a, "bDeleteMe").as_bool()) rt.call(a, "PhysicsVolumeChange", {Value::object(now)});
                prop(a, "PhysicsVolume") = Value::object(now);
                if (!prop(a, "bDeleteMe").as_bool()) rt.call(now, "ActorEnteredVolume", {Value::object(a)});
            }
        }
    }
    if (prop(a, "bDeleteMe").as_bool()) return;
    if (pawn) {
        const Vec3 head{loc[0], loc[1], loc[2] + prop(a, "BaseEyeHeight").as_float()};
        Object* now = physics_volume_at(head);
        Value& cur = prop(a, "HeadVolume");
        if (now && now != cur.o) {
            if (quiet || !cur.o) {
                cur = Value::object(now);
            } else {
                Object* controller = prop(a, "Controller").o;
                const bool handled = controller && !prop(controller, "bDeleteMe").as_bool() &&
                                     rt.call(controller, "NotifyHeadVolumeChange", {Value::object(now)}).as_bool();
                if (!handled && !prop(a, "bDeleteMe").as_bool()) rt.call(a, "HeadVolumeChange", {Value::object(now)});
                prop(a, "HeadVolume") = Value::object(now);
            }
        }
    }
    if (prop(a, "bDeleteMe").as_bool()) return;
    // Region: PointRegion (Zone, iLeaf, ZoneNumber).
    Value& region = prop(a, "Region");
    if (region.type != ValueType::Struct || region.elems.empty()) return;
    Object* zone = zone_at(loc);
    Object* old = region.elems[0].o;
    if (!zone || zone == old) return;
    if (!quiet && old) {
        rt.call(old, "ActorLeaving", {Value::object(a)});
        if (!prop(a, "bDeleteMe").as_bool()) rt.call(a, "ZoneChange", {Value::object(zone)});
    }
    if (prop(a, "bDeleteMe").as_bool()) return;
    prop(a, "Region").elems[0] = Value::object(zone);
    if (!quiet && old) rt.call(zone, "ActorEntered", {Value::object(a)});
}

// The level's PhysicsVolumes (for physics_volume_at), and every actor's
// volumes and zone as play starts, with no events (Unreal's SetZone(1,1)).
void World::start_zones() {
    physics_volumes_.clear();
    volume_shapes_.clear();
    if (!physics_volume_class_) physics_volume_class_ = rt.find_class("Engine", "PhysicsVolume");
    for (Object* a : actors)
        if (physics_volume_class_ && a->is_a(physics_volume_class_) && volume_shape(a)) physics_volumes_.push_back(a);
    for (Object* a : std::vector<Object*>(actors)) update_zone(a, true);
    if (log_on())
        for (Object* v : physics_volumes_) {
            const VolumeShape* sh = volume_shape(v);
            const Vec3 l = vec_of(prop(v, "Location"));
            std::fprintf(stderr, "volume: %s at (%.0f %.0f %.0f), brush (%.0f %.0f %.0f)..(%.0f %.0f %.0f), %zu nodes, holds its location: %d\n",
                         rt.describe(Value::object(v)).c_str(), l[0], l[1], l[2], sh->lo[0], sh->lo[1], sh->lo[2], sh->hi[0], sh->hi[1],
                         sh->hi[2], sh->model->nodes.size(), volume_contains(v, l) ? 1 : 0);
            const Vec3 pv = vec_of(prop(v, "PrePivot"));
            const Vec3 c{(sh->lo[0] + sh->hi[0]) / 2 - pv[0] + l[0], (sh->lo[1] + sh->hi[1]) / 2 - pv[1] + l[1], (sh->lo[2] + sh->hi[2]) / 2 - pv[2] + l[2]};
            const Value& rr = prop(v, "Rotation");
            std::fprintf(stderr, "volume:   prepivot (%.0f %.0f %.0f) rot %d %d %d; centre (%.0f %.0f %.0f) inside: %d\n", pv[0], pv[1], pv[2],
                         rr.elems.size() > 2 ? rr.elems[0].as_int() : 0, rr.elems.size() > 2 ? rr.elems[1].as_int() : 0,
                         rr.elems.size() > 2 ? rr.elems[2].as_int() : 0, c[0], c[1], c[2], volume_contains(v, c) ? 1 : 0);
        }
}

// Actors that moved since their zone was last found get it found again
// (Unreal does it in each move).
void World::update_zones() {
    std::map<Object*, Vec3> seen;
    for (Object* a : std::vector<Object*>(actors)) {
        if (prop(a, "bDeleteMe").as_bool() || prop(a, "bStatic").as_bool()) continue;
        const Vec3 l = vec_of(prop(a, "Location"));
        auto it = zone_locations_.find(a);
        if (it == zone_locations_.end() || it->second != l) update_zone(a);
        if (!prop(a, "bDeleteMe").as_bool()) seen[a] = vec_of(prop(a, "Location"));
    }
    zone_locations_ = std::move(seen);
}

// A volume spawned during play takes part in volume lookups.
void World::note_spawned_volume(Object* a) {
    if (!physics_volume_class_) physics_volume_class_ = rt.find_class("Engine", "PhysicsVolume");
    if (physics_volume_class_ && a->is_a(physics_volume_class_) && volume_shape(a)) physics_volumes_.push_back(a);
}

void register_volume_natives(Runtime& rt) {
    // Volume.Encompasses(Other): whether the actor's location is inside.
    rt.register_native("Volume", "Encompasses", [&rt](Frame&, Object* self, std::vector<Value*>& a, Value& r) {
        r = Value::boolean(rt.world && a[0]->o && rt.world->volume_contains(self, vec_of(rt.prop(a[0]->o, "Location"))));
    });
}

}  // namespace lapifors::vm
