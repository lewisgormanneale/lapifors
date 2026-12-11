// Navigation and AI movement: the level's path network (NavigationPoints
// linked by ReachSpecs, as the editor built them), routes through it, and the
// latent Controller natives scripts use to move pawns (MoveTo, MoveToward,
// FinishRotation, WaitForLanding). A simplified version of Unreal's own:
// routes are shortest paths by the specs' distances, reachability is a walk
// along a straight line against the level's collision, and a moving pawn is
// steered by its Acceleration, so the walking physics moves it.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <queue>
#include <string_view>
#include <unordered_map>

#include "vm/world.h"

namespace lapifors::vm {

namespace {

using Vec = unreal::Vec3;
using Args = std::vector<Value*>;

// Latent actions, numbered by their natives as the engine does.
constexpr int kLatentMoveTo = 500, kLatentMoveToward = 502, kLatentFinishRotation = 508, kLatentWaitForLanding = 527;
constexpr std::uint8_t kPhysWalking = 1, kPhysFalling = 2;
constexpr float kMaxStepHeight = 35.0f;
constexpr float kMinFloorZ = 0.7f;
constexpr float kMaxDrop = 100.0f;           // how far a reachability walk may step down
constexpr float kMaxWalkTest = 4000.0f;      // longer straight walks are not tried
constexpr float kAnchorDistance = 1200.0f;   // Unreal's MAXPATHDIST: nodes this near can be start or end points
constexpr int kRouteCacheSize = 16;
constexpr int kReachProscribed = 128;
constexpr float kPi = 3.14159265f;

Vec vec_of(const Value& v) {
    Vec out{};
    for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
    return out;
}

void set_vec(Value& v, const Vec& x) {
    if (v.elems.size() < 3) return;
    for (std::size_t i = 0; i < 3; ++i) v.elems[i] = Value::flt(x[i]);
}

// The unit vector a rotator (Pitch, Yaw, Roll in 65536ths of a turn) faces.
Vec dir_of(const Value& rot) {
    const float pitch = rot.elems.size() > 0 ? rot.elems[0].as_float() * 2 * kPi / 65536 : 0;
    const float yaw = rot.elems.size() > 1 ? rot.elems[1].as_float() * 2 * kPi / 65536 : 0;
    return {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
}

float dist2d(const Vec& a, const Vec& b) { return std::hypot(a[0] - b[0], a[1] - b[1]); }
float dist3d(const Vec& a, const Vec& b) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])); }

bool log_on() {
    static const bool on = std::getenv("LAPIFORS_NAV_LOG") != nullptr;
    return on;
}

// LAPIFORS_NAV_LOG=2 also says why straight walks fail.
bool log_walks() {
    static const bool on = std::getenv("LAPIFORS_NAV_LOG") && std::string_view(std::getenv("LAPIFORS_NAV_LOG")) == "2";
    return on;
}

}  // namespace

struct World::NavGraph {
    struct Edge {
        int to = 0;
        float distance = 0;
        float radius = 0, height = 0;
    };
    struct Node {
        Object* actor = nullptr;
        Vec location{};
        std::vector<Edge> edges;
    };
    std::vector<Node> nodes;
    std::unordered_map<Object*, int> index;
};

const World::NavGraph& World::nav() {
    if (nav_) return *nav_;
    nav_ = std::make_shared<NavGraph>();
    Class* nav_class = rt.find_class("Engine", "NavigationPoint");
    if (!nav_class) return *nav_;
    for (Object* a : actors) {
        if (!a->is_a(nav_class) || prop(a, "bDeleteMe").as_bool()) continue;
        nav_->index[a] = static_cast<int>(nav_->nodes.size());
        nav_->nodes.push_back({a, vec_of(prop(a, "Location")), {}});
    }
    std::size_t edges = 0;
    for (auto& n : nav_->nodes) {
        for (const Value& spec : prop(n.actor, "PathList").elems) {
            if (!spec.o) continue;
            if (prop(spec.o, "reachFlags").as_int() & kReachProscribed) continue;
            auto it = nav_->index.find(prop(spec.o, "End").o);
            if (it == nav_->index.end()) continue;
            n.edges.push_back({it->second, static_cast<float>(prop(spec.o, "Distance").as_int()),
                               prop(spec.o, "CollisionRadius").as_float(), prop(spec.o, "CollisionHeight").as_float()});
            ++edges;
        }
    }
    if (log_on())
        std::fprintf(stderr, "nav: %zu navigation points, %zu paths\n", nav_->nodes.size(), edges);
    return *nav_;
}

bool World::ai_moving(Object* pawn) const {
    for (const auto& [controller, m] : moves_)
        if (rt.prop(controller, "Pawn").o == pawn) return true;
    return false;
}

void World::forget_navigation(Object* a) {
    moves_.erase(a);
    moving_anim_.erase(a);
    landing_wait_.erase(a);
}

// Walks in steps along the straight line: no wall in the way (at the
// cylinder's middle, top and just above a step), and floor under every step
// that is no more than a step up or a short drop down.
bool World::walk_reachable(const Vec& start, const Vec& goal, float radius, float height, float goal_radius,
                           float goal_height) const {
    const float total = dist2d(start, goal);
    if (total > kMaxWalkTest) return false;
    if (!model) return true;
    radius = std::max(radius, 1.0f);
    height = std::max(height, 1.0f);
    // Reaching the goal's cylinder is enough.
    const float reach = std::max(0.0f, total - std::max(goal_radius, 4.0f));
    if (reach < 0.5f) return std::fabs(goal[2] - start[2]) <= height + goal_height + kMaxStepHeight;
    const float dx = (goal[0] - start[0]) / total, dy = (goal[1] - start[1]) / total;
    const float step = std::clamp(radius, 16.0f, 48.0f);
    const int steps = static_cast<int>(std::ceil(reach / step));
    Vec cur = start;
    for (int i = 1; i <= steps; ++i) {
        const float along = std::min(reach, static_cast<float>(i) * step);
        const Vec next{start[0] + dx * along, start[1] + dy * along, cur[2]};
        const float ahead = i < steps ? radius : 0.0f;  // the cylinder's front edge
        const float levels[3] = {0.0f, -(height - kMaxStepHeight - 1.0f), height * 0.8f};
        for (float dz : levels) {
            if (dz < -height) continue;
            const Vec from{cur[0], cur[1], cur[2] + dz};
            const Vec to{next[0] + dx * ahead, next[1] + dy * ahead, cur[2] + dz};
            if (auto h = trace(from, to); h && std::fabs(h->normal[2]) < kMinFloorZ) {
                if (log_walks())
                    std::fprintf(stderr, "walk: (%.0f %.0f %.0f) to (%.0f %.0f %.0f): wall at (%.0f %.0f %.0f) normal (%.2f %.2f %.2f), probe %.0f\n",
                                 start[0], start[1], start[2], goal[0], goal[1], goal[2], h->location[0], h->location[1], h->location[2],
                                 h->normal[0], h->normal[1], h->normal[2], dz);
                return false;
            }
        }
        const auto floor = trace({next[0], next[1], cur[2] + kMaxStepHeight}, {next[0], next[1], cur[2] - height - kMaxDrop});
        if (!floor || floor->normal[2] < kMinFloorZ) {
            if (log_walks())
                std::fprintf(stderr, "walk: (%.0f %.0f %.0f) to (%.0f %.0f %.0f): no floor at (%.0f %.0f), from z %.0f%s\n", start[0], start[1],
                             start[2], goal[0], goal[1], goal[2], next[0], next[1], cur[2], floor ? " (too steep)" : "");
            return false;
        }
        cur = {next[0], next[1], floor->location[2] + height};
    }
    const bool level = std::fabs(cur[2] - goal[2]) <= height + goal_height + kMaxStepHeight;
    if (!level && log_walks())
        std::fprintf(stderr, "walk: (%.0f %.0f %.0f) to (%.0f %.0f %.0f): ends at height %.0f\n", start[0], start[1], start[2], goal[0], goal[1],
                     goal[2], cur[2]);
    return level;
}

// Shortest route by the network's distances, from the navigation points the
// pawn can walk to directly, to the goal (a navigation point, or one from which
// the goal can be walked to).
Object* World::find_path(Object* controller, Object* goal_actor, const Vec* goal_point) {
    Object* pawn = prop(controller, "Pawn").o;
    if (!pawn || (!goal_actor && !goal_point)) return nullptr;
    const NavGraph& g = nav();
    if (g.nodes.empty()) return nullptr;
    const Vec from = vec_of(prop(pawn, "Location"));
    const float radius = prop(pawn, "CollisionRadius").as_float(), height = prop(pawn, "CollisionHeight").as_float();
    const Vec goal = goal_actor ? vec_of(prop(goal_actor, "Location")) : *goal_point;
    const float goal_radius = goal_actor ? prop(goal_actor, "CollisionRadius").as_float() : 0.0f;
    const float goal_height = goal_actor ? prop(goal_actor, "CollisionHeight").as_float() : 0.0f;

    // Up to `limit` nearest nodes within reach of a place, by a walk test.
    auto anchors = [&](const Vec& at, bool towards_node, std::size_t limit) {
        std::vector<std::pair<float, int>> near;
        for (std::size_t i = 0; i < g.nodes.size(); ++i) {
            if (prop(g.nodes[i].actor, "bBlocked").as_bool()) continue;
            const float d = dist3d(at, g.nodes[i].location);
            if (d <= kAnchorDistance) near.emplace_back(d, static_cast<int>(i));
        }
        std::sort(near.begin(), near.end());
        std::vector<std::pair<float, int>> out;
        for (const auto& [d, i] : near) {
            if (out.size() >= limit) break;
            const Object* node = g.nodes[static_cast<std::size_t>(i)].actor;
            const float nr = prop(const_cast<Object*>(node), "CollisionRadius").as_float();
            const float nh = prop(const_cast<Object*>(node), "CollisionHeight").as_float();
            const bool ok = towards_node ? walk_reachable(at, g.nodes[static_cast<std::size_t>(i)].location, radius, height, nr, nh)
                                         : walk_reachable(g.nodes[static_cast<std::size_t>(i)].location, at, radius, height, goal_radius, goal_height);
            if (ok) out.emplace_back(d, i);
        }
        return out;
    };

    const auto starts = anchors(from, true, 6);
    if (starts.empty()) {
        if (log_on()) std::fprintf(stderr, "nav: %s finds no navigation point it can reach\n", rt.describe(Value::object(pawn)).c_str());
        return nullptr;
    }
    std::vector<float> goal_extra(g.nodes.size(), -1.0f);
    if (goal_actor) {
        if (auto it = g.index.find(goal_actor); it != g.index.end()) goal_extra[static_cast<std::size_t>(it->second)] = 0;
    }
    if (std::none_of(goal_extra.begin(), goal_extra.end(), [](float e) { return e >= 0; }))
        for (const auto& [d, i] : anchors(goal, false, 6)) goal_extra[static_cast<std::size_t>(i)] = d;
    if (std::none_of(goal_extra.begin(), goal_extra.end(), [](float e) { return e >= 0; })) {
        if (log_on()) std::fprintf(stderr, "nav: no navigation point leads to the goal of %s\n", rt.describe(Value::object(pawn)).c_str());
        return nullptr;
    }

    // Dijkstra, first only along paths wide and tall enough for the pawn, then
    // along any path (the editor's sizes can be stricter than the game needs).
    std::vector<float> best;
    std::vector<int> prev;
    int end = -1;
    for (int pass = 0; pass < 2 && end < 0; ++pass) {
        best.assign(g.nodes.size(), 1e30f);
        prev.assign(g.nodes.size(), -1);
        using Item = std::pair<float, int>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
        for (const auto& [d, i] : starts) {
            best[static_cast<std::size_t>(i)] = d;
            open.emplace(d, i);
        }
        while (!open.empty()) {
            const auto [d, i] = open.top();
            open.pop();
            if (d > best[static_cast<std::size_t>(i)]) continue;
            for (const auto& e : g.nodes[static_cast<std::size_t>(i)].edges) {
                if (pass == 0 && (e.radius < radius || e.height < height)) continue;
                Object* to = g.nodes[static_cast<std::size_t>(e.to)].actor;
                if (prop(to, "bBlocked").as_bool()) continue;
                const float nd = d + std::max(1.0f, e.distance) + static_cast<float>(std::max(0, prop(to, "ExtraCost").as_int()));
                if (nd < best[static_cast<std::size_t>(e.to)]) {
                    best[static_cast<std::size_t>(e.to)] = nd;
                    prev[static_cast<std::size_t>(e.to)] = i;
                    open.emplace(nd, e.to);
                }
            }
        }
        float end_cost = 1e30f;
        for (std::size_t i = 0; i < g.nodes.size(); ++i)
            if (goal_extra[i] >= 0 && best[i] < 1e29f && best[i] + goal_extra[i] < end_cost) {
                end_cost = best[i] + goal_extra[i];
                end = static_cast<int>(i);
            }
    }
    if (end < 0) {
        if (log_on()) std::fprintf(stderr, "nav: no route for %s\n", rt.describe(Value::object(pawn)).c_str());
        return nullptr;
    }
    std::vector<Object*> route;
    for (int i = end; i >= 0; i = prev[static_cast<std::size_t>(i)]) route.push_back(g.nodes[static_cast<std::size_t>(i)].actor);
    std::reverse(route.begin(), route.end());
    // Skip a first point already reached, or one the pawn can pass by because
    // it can walk straight to the next.
    if (route.size() > 1) {
        const Vec first = vec_of(prop(route[0], "Location"));
        const Vec second = vec_of(prop(route[1], "Location"));
        // Heights as tick_move reaches a point: the pawn's and the point's
        // own (a small creature's middle is well below a path node's).
        const bool at_first = dist2d(from, first) <= std::max(radius, 16.0f) &&
                              std::fabs(from[2] - first[2]) <=
                                  height + prop(route[0], "CollisionHeight").as_float() + kMaxStepHeight;
        if (at_first || (dist2d(from, second) < dist2d(from, first) + dist2d(first, second) &&
                         walk_reachable(from, second, radius, height, prop(route[1], "CollisionRadius").as_float(),
                                        prop(route[1], "CollisionHeight").as_float())))
            route.erase(route.begin());
    }
    if (Property* cache = controller->cls->find_property(intern("RouteCache"))) {
        for (int i = 0; i < std::min(cache->array_dim, kRouteCacheSize); ++i)
            rt.property_ref(controller, *cache, i) = Value::object(static_cast<std::size_t>(i) < route.size() ? route[static_cast<std::size_t>(i)] : nullptr);
    }
    prop(controller, "RouteGoal") = Value::object(route.back());
    prop(controller, "RouteDist") = Value::flt(best[static_cast<std::size_t>(end)]);
    if (log_on())
        std::fprintf(stderr, "nav: %s route of %zu points (%.0f units), next %s\n", rt.describe(Value::object(pawn)).c_str(),
                     route.size(), best[static_cast<std::size_t>(end)], rt.describe(Value::object(route.front())).c_str());
    return route.front();
}

void World::start_move(Object* controller, Object* target, const Vec& destination, float offset) {
    Object* pawn = prop(controller, "Pawn").o;
    Move m;
    m.target = target;
    m.destination = destination;
    m.offset = offset;
    float speed = prop(pawn, "GroundSpeed").as_float();
    if (prop(pawn, "bIsWalking").as_bool() && prop(pawn, "WalkingPct").as_float() > 0) speed *= prop(pawn, "WalkingPct").as_float();
    // As the engine's MoveTimer: time enough to get there, and some more.
    m.timer = 1.0f + 1.3f * dist2d(vec_of(prop(pawn, "Location")), destination) / std::max(speed, 10.0f);
    prop(controller, "MoveTimer") = Value::flt(m.timer);
    set_vec(prop(controller, "Destination"), destination);
    moves_[controller] = m;
    controller->latent_action = target ? kLatentMoveToward : kLatentMoveTo;
    if (log_on())
        std::fprintf(stderr, "nav: %s moves to %s (%.0f units; speed %.0f, walking %d, collide world %d, physics %d, t=%.1f)\n",
                     rt.describe(Value::object(pawn)).c_str(), target ? rt.describe(Value::object(target)).c_str() : "a point",
                     dist2d(vec_of(prop(pawn, "Location")), destination), speed, prop(pawn, "bIsWalking").as_bool(),
                     prop(pawn, "bCollideWorld").as_bool(), prop(pawn, "Physics").as_int(), rt.time);
    if (prop(pawn, "Physics").as_int() == 0) prop(pawn, "Physics") = Value::byte(kPhysWalking);
}

void World::tick_move(Object* controller, Object* pawn, Move& m, float dt) {
    const Vec loc = vec_of(prop(pawn, "Location"));
    if (m.target) m.destination = vec_of(prop(m.target, "Location"));
    set_vec(prop(controller, "Destination"), m.destination);
    const float radius = prop(pawn, "CollisionRadius").as_float(), height = prop(pawn, "CollisionHeight").as_float();
    float goal_radius = 0, goal_height = 0;
    if (m.target) {
        goal_height = prop(m.target, "CollisionHeight").as_float();
        // Something solid is reached at its edge; a navigation point at its middle.
        if (prop(m.target, "bCollideActors").as_bool() && prop(m.target, "bBlockActors").as_bool())
            goal_radius = prop(m.target, "CollisionRadius").as_float();
    }
    // Flying and swimming pawns move in three dimensions: the goal is reached
    // in space, not at its height.
    const int physics = prop(pawn, "Physics").as_int();
    const bool airborne = physics == kPhysFlying || physics == kPhysSwimming;
    const float d = airborne ? std::hypot(dist2d(loc, m.destination), loc[2] - m.destination[2]) : dist2d(loc, m.destination);
    const float threshold = (goal_radius > 0 ? radius + goal_radius + 2.0f : 6.0f) + m.offset;
    const bool level = airborne || std::fabs(loc[2] - m.destination[2]) <= height + goal_height + kMaxStepHeight;
    auto finish = [&](bool success) {
        prop(controller, "bMoveToSuccess") = Value::boolean(success);
        set_vec(prop(pawn, "Acceleration"), {0, 0, 0});
        controller->latent_action = 0;
        if (log_on())
            std::fprintf(stderr, "nav: %s %s %s (%.0f units away; at %.0f %.0f %.0f, goal %.0f %.0f %.0f; physics %d, timer %.1f, stuck %.1f, t=%.1f)\n",
                         rt.describe(Value::object(pawn)).c_str(), success ? "reached" : "gave up on",
                         m.target ? rt.describe(Value::object(m.target)).c_str() : "a point", d, loc[0], loc[1], loc[2], m.destination[0],
                         m.destination[1], m.destination[2], prop(pawn, "Physics").as_int(), m.timer, m.stuck, rt.time);
    };
    if (d <= threshold && level) return finish(true);
    // Not getting closer: close enough is reached, otherwise give up.
    if (d < m.best - 1.0f) {
        m.best = d;
        m.stuck = 0;
    } else {
        m.stuck += dt;
    }
    m.timer -= dt;
    prop(controller, "MoveTimer") = Value::flt(m.timer);
    if (m.stuck > 0.5f && d <= radius + std::max(goal_radius, 16.0f) + m.offset && level) return finish(true);
    if (m.timer <= 0 || m.stuck > 2.0f) return finish(false);
    // Steer: full acceleration toward the goal, less on the last step so the
    // pawn stops on it instead of overshooting.
    if (airborne) {
        const float accel = std::max(1.0f, prop(pawn, "AccelRate").as_float());
        const float inv = 1.0f / std::max(d, 0.001f);
        set_vec(prop(pawn, "Acceleration"), {(m.destination[0] - loc[0]) * inv * accel, (m.destination[1] - loc[1]) * inv * accel,
                                             (m.destination[2] - loc[2]) * inv * accel});
        return;
    }
    if (physics != kPhysWalking) return;
    const float accel = std::max(1.0f, prop(pawn, "AccelRate").as_float());
    float speed = prop(pawn, "GroundSpeed").as_float();
    if (prop(pawn, "bIsWalking").as_bool() && prop(pawn, "WalkingPct").as_float() > 0) speed *= prop(pawn, "WalkingPct").as_float();
    const float step = speed * std::max(dt, 1.0f / 120.0f);
    const float scale = step > 0 && d < step ? d / step : 1.0f;
    const float nx = (m.destination[0] - loc[0]) / std::max(d, 0.001f), ny = (m.destination[1] - loc[1]) / std::max(d, 0.001f);
    set_vec(prop(pawn, "Acceleration"), {nx * accel * scale, ny * accel * scale, 0});
}

// AI pawns turn (at their RotationRate) toward their controller's Focus, or
// toward where they are going.
void World::turn_pawn(Object* controller, Object* pawn, float dt) {
    const Vec loc = vec_of(prop(pawn, "Location"));
    Vec look{};
    bool have = false;
    if (Object* focus = prop(controller, "Focus").o; focus && focus != pawn && !prop(focus, "bDeleteMe").as_bool()) {
        look = vec_of(prop(focus, "Location"));
        have = true;
    } else if (auto it = moves_.find(controller); it != moves_.end()) {
        look = it->second.destination;
        have = true;
    } else if (controller->latent_action == kLatentFinishRotation) {
        look = vec_of(prop(controller, "FocalPoint"));
        have = true;
    }
    if (have) set_vec(prop(controller, "FocalPoint"), look);
    // A pawn standing on the point it faces (a move that ended a step past
    // its mark) keeps its heading rather than turning about to face its feet.
    const bool on_it = have && moves_.find(controller) == moves_.end() &&
                       dist2d(loc, look) < prop(pawn, "CollisionRadius").as_float();
    if (!have || dist2d(loc, look) < 1.0f || (on_it && controller->latent_action != kLatentFinishRotation)) {
        if (controller->latent_action == kLatentFinishRotation) controller->latent_action = 0;
        return;
    }
    const Value& rot = prop(pawn, "Rotation");
    if (rot.elems.size() < 3) return;
    const int want = static_cast<int>(std::lround(std::atan2(look[1] - loc[1], look[0] - loc[0]) * 32768.0f / kPi)) & 0xFFFF;
    // Pitch toward the focus only when flying or swimming (Unreal's rotateToward).
    const int physics = prop(pawn, "Physics").as_int();
    int pitch = 0;
    if (physics == kPhysFlying || physics == kPhysSwimming)
        pitch = static_cast<int>(std::lround(std::atan2(look[2] - loc[2], dist2d(loc, look)) * 32768.0f / kPi)) & 0xFFFF;
    const int new_yaw = pawn_rotation(pawn, {pitch, want, 0}, dt, 20000);
    if (Value& cr = prop(controller, "Rotation"); cr.elems.size() >= 3) cr.elems[1] = Value::integer(new_yaw);
    if (controller->latent_action == kLatentFinishRotation) {
        int left = (want - new_yaw) & 0xFFFF;
        if (left > 32768) left -= 65536;
        if (std::abs(left) < 2000) controller->latent_action = 0;
    }
}

// The player's pawn turns (at its RotationRate) toward the rotation its
// controller wants: KW's hero controller sets DesiredRotation to the camera's
// rotation each move, so the mouse turns Harry; scripts that want him to face
// something (a vendor, say) set DesiredRotation themselves.
void World::turn_player_pawn(Object* controller, Object* pawn, float dt) {
    if (!prop(controller, "bRotateToDesired").as_bool() || prop(pawn, "Controller").o != controller) return;
    if (prop(controller, "bStasis").as_bool()) return;
    const int phys = prop(pawn, "Physics").as_int();
    if (phys == 0 || phys == kPhysInterpolating || phys == kPhysMovingBrush) return;
    const Value& desired = prop(controller, "DesiredRotation");
    if (desired.elems.size() < 3) return;
    pawn_rotation(pawn, {desired.elems[0].as_int(), desired.elems[1].as_int(), desired.elems[2].as_int()}, dt, 45000);
}

// Unreal's APawn::physicsRotation: the pawn turns toward `desired` (pitch,
// yaw, roll) at its RotationRate. Walking or falling pawns stay level unless
// they roll to desired (the hippogriff banks and dives); roll is kept only by
// bRollToDesired pawns. Returns the new yaw.
int World::pawn_rotation(Object* pawn, std::array<int, 3> desired, float dt, int default_yaw_rate) {
    Value& rot = prop(pawn, "Rotation");
    if (rot.elems.size() < 3) return 0;
    const int physics = prop(pawn, "Physics").as_int();
    const bool roll_to_desired = prop(pawn, "bRollToDesired").as_bool();
    if (!roll_to_desired && (physics == kPhysWalking || physics == kPhysFalling)) desired[0] = 0;
    if (!roll_to_desired) desired[2] = 0;
    const Value& rate_v = prop(pawn, "RotationRate");
    std::array<int, 3> rate{};
    for (std::size_t k = 0; k < 3 && k < rate_v.elems.size(); ++k) rate[k] = std::abs(rate_v.elems[k].as_int());
    if (rate[1] <= 0) rate[1] = default_yaw_rate;
    for (std::size_t k = 0; k < 3; ++k) {
        const int now = rot.elems[k].as_int() & 0xFFFF;
        if (rate[k] <= 0 || ((desired[k] - now) & 0xFFFF) == 0) continue;
        // At least a unit a tick, so a slow rate still gets there.
        const int step = std::max(1, static_cast<int>(static_cast<float>(rate[k]) * dt));
        rot.elems[k] = Value::integer(fixed_turn(now, desired[k], step));
    }
    if (Value& dr = prop(pawn, "DesiredRotation"); dr.elems.size() >= 3)
        for (std::size_t k = 0; k < 3; ++k) dr.elems[k] = Value::integer(desired[k] & 0xFFFF);
    return rot.elems[1].as_int() & 0xFFFF;
}

// Pawns that ask the engine to animate their movement (bPhysicsAnimUpdate)
// loop MovementAnims (forward, back, left, right, by the way they move
// relative to their facing) while they walk, and stand again when they stop.
//
// Taking to the air plays PlayJump (going up) or PlayFalling, as UE2's
// UpdateMovementAnimation does when Physics leaves OldPhysics for falling
// (KWPawn's PlayJump plays the takeoff on channel 1; landing is Landed's).
void World::update_movement_anim(Object* pawn) {
    if (!prop(pawn, "bPhysicsAnimUpdate").as_bool() || !prop(pawn, "Mesh").o) {
        moving_anim_.erase(pawn);
        return;
    }
    const int physics = prop(pawn, "Physics").as_int();
    Value& old = prop(pawn, "OldPhysics");
    const int old_physics = old.as_int();
    old = Value::byte(static_cast<std::uint8_t>(physics));
    if (physics == kPhysFalling && old_physics != kPhysFalling) {
        const Vec vel = vec_of(prop(pawn, "Velocity"));
        rt.call(pawn, vel[2] > 0 ? "PlayJump" : "PlayFalling", {});
        if (prop(pawn, "bDeleteMe").as_bool()) return;
    }
    if (physics != kPhysWalking) return;
    const Vec vel = vec_of(prop(pawn, "Velocity"));
    const float speed = std::hypot(vel[0], vel[1]);
    bool& was = moving_anim_[pawn];
    if (speed < 10.0f) {
        if (was) {
            was = false;
            rt.call(pawn, "AnimateStanding", {});
        }
        return;
    }
    const Value& rot = prop(pawn, "Rotation");
    const float yaw = rot.elems.size() >= 2 ? static_cast<float>(rot.elems[1].as_int()) * kPi / 32768.0f : 0.0f;
    const float fx = std::cos(yaw), fy = std::sin(yaw);
    const float forward = (vel[0] * fx + vel[1] * fy) / speed, right = (vel[1] * fx - vel[0] * fy) / speed;
    int dir = 0;
    if (std::fabs(forward) >= std::fabs(right)) dir = forward >= 0 ? 0 : 1;
    else dir = right >= 0 ? 3 : 2;
    Property* anims = pawn->cls->find_property(intern("MovementAnims"));
    if (!anims || dir >= anims->array_dim) return;
    const NameId seq = rt.property_ref(pawn, *anims, dir).i;
    if (!seq) return;
    float full = prop(pawn, "GroundSpeed").as_float();
    if (prop(pawn, "bIsWalking").as_bool() && prop(pawn, "WalkingPct").as_float() > 0) full *= prop(pawn, "WalkingPct").as_float();
    const float rate = std::clamp(full > 0 ? speed / full : 1.0f, 0.3f, 1.5f);
    // LoopAnim on the running loop only changes its speed.
    if (!was && log_on())
        std::fprintf(stderr, "nav: %s walks with %s (rate %.2f)\n", rt.describe(Value::object(pawn)).c_str(), name_text(seq).c_str(), rate);
    play_anim(pawn, seq, rate, true, 0);
    was = true;
}

void World::tick_ai(float dt) {
    static Class* controller_class = nullptr;
    static Class* player_class = nullptr;
    static Class* pawn_class = nullptr;
    if (!controller_class) controller_class = rt.find_class("Engine", "Controller");
    if (!player_class) player_class = rt.find_class("Engine", "PlayerController");
    if (!pawn_class) pawn_class = rt.find_class("Engine", "Pawn");
    for (Object* a : std::vector<Object*>(actors)) {
        if (prop(a, "bDeleteMe").as_bool()) continue;
        if (pawn_class && a->is_a(pawn_class)) {
            update_movement_anim(a);
            continue;
        }
        if (!controller_class || !a->is_a(controller_class)) continue;
        if (prop(a, "bStasis").as_bool()) continue;  // frozen, as in World::tick
        Object* pawn = prop(a, "Pawn").o;
        auto move = moves_.find(a);
        if (move != moves_.end()) {
            // A state change or a new latent action ended the move.
            const bool active = a->latent_action == kLatentMoveTo || a->latent_action == kLatentMoveToward;
            if (!active || !pawn || prop(pawn, "bDeleteMe").as_bool()) {
                if (pawn) set_vec(prop(pawn, "Acceleration"), {0, 0, 0});
                if (active) a->latent_action = 0;
                moves_.erase(move);
                move = moves_.end();
            } else {
                tick_move(a, pawn, move->second, dt);
                if (a->latent_action == 0) {
                    moves_.erase(move);
                    move = moves_.end();
                }
            }
        }
        if (a->latent_action == kLatentWaitForLanding) {
            float& waited = landing_wait_[a];
            waited += dt;
            if (!pawn || prop(pawn, "Physics").as_int() != kPhysFalling || waited > 4.0f) {
                a->latent_action = 0;
                landing_wait_.erase(a);
            }
        }
        if (pawn && !prop(pawn, "bDeleteMe").as_bool() && !(player_class && a->is_a(player_class))) turn_pawn(a, pawn, dt);
        else if (pawn && !prop(pawn, "bDeleteMe").as_bool()) turn_player_pawn(a, pawn, dt);
        else if (a->latent_action == kLatentFinishRotation) a->latent_action = 0;
    }
    // Sight, five times a second as Unreal's SightCounter.
    sight_timer_ -= dt;
    if (sight_timer_ <= 0) {
        sight_timer_ = 0.2f;
        check_sight();
    }
}

// SeePlayer: an AI controller whose pawn sees a player's pawn (within its
// SightRadius and PeripheralVision cone, with a clear line from its eyes) is
// told so, every check while it sees it (fire crabs set on Harry this way).
void World::check_sight() {
    static Class* controller_class = rt.find_class("Engine", "Controller");
    static Class* player_class = rt.find_class("Engine", "PlayerController");
    static const NameId see_player = intern("SeePlayer");
    if (!controller_class || !player_class) return;
    std::vector<Object*> players;
    for (Object* a : actors) {
        if (!a->is_a(player_class) || prop(a, "bDeleteMe").as_bool()) continue;
        Object* p = prop(a, "Pawn").o;
        if (p && !prop(p, "bDeleteMe").as_bool() && !prop(p, "bHidden").as_bool()) players.push_back(p);
    }
    if (players.empty()) return;
    static const bool log = std::getenv("LAPIFORS_SIGHT_LOG") != nullptr;
    for (Object* c : std::vector<Object*>(actors)) {
        if (!c->is_a(controller_class) || c->is_a(player_class) || prop(c, "bDeleteMe").as_bool() || !c->probing(see_player) ||
            prop(c, "bStasis").as_bool())
            continue;
        Function* fn = rt.find_function(c, see_player);
        // The engine's own SeePlayer is empty: skip the traces for it.
        if (!fn || fn->owner == controller_class) continue;
        Object* pawn = prop(c, "Pawn").o;
        if (!pawn || prop(pawn, "bDeleteMe").as_bool()) continue;
        const Vec eye = [&] {
            Vec e = vec_of(prop(pawn, "Location"));
            e[2] += prop(pawn, "BaseEyeHeight").as_float();
            return e;
        }();
        const float radius = prop(pawn, "SightRadius").as_float();
        const float cone = prop(pawn, "PeripheralVision").as_float();
        // Unreal looks along the controller's rotation; here AI pawns turn to
        // their controller's focus, so the pawn's rotation stands for it.
        const Vec facing = dir_of(prop(pawn, "Rotation"));
        for (Object* p : players) {
            const Vec target = vec_of(prop(p, "Location"));
            const Vec d{target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
            const float dist = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (dist > radius || dist <= 0) continue;
            if ((d[0] * facing[0] + d[1] * facing[1] + d[2] * facing[2]) / dist < cone) continue;
            if (trace(eye, target)) continue;
            if (log) std::fprintf(stderr, "sight: %s sees %s\n", rt.describe(Value::object(c)).c_str(), rt.describe(Value::object(p)).c_str());
            rt.call(c, "SeePlayer", {Value::object(p)});
            break;
        }
    }
}

Object* World::local_view_target() {
    static Class* player_controller = nullptr;
    if (!player_controller) player_controller = rt.find_class("Engine.PlayerController");
    if (!player_controller) return nullptr;
    auto usable = [&](Object* c) {
        return c && !prop(c, "bDeleteMe").as_bool() && prop(c, "Player").o && c->is_a(player_controller);
    };
    if (!usable(local_player_) || std::find(actors.begin(), actors.end(), local_player_) == actors.end()) {
        local_player_ = nullptr;
        for (Object* c : actors)
            if (usable(c)) {
                local_player_ = c;
                break;
            }
    }
    if (!local_player_) return nullptr;
    Object* view = prop(local_player_, "ViewTarget").o;
    if (!view || prop(view, "bDeleteMe").as_bool()) view = prop(local_player_, "Pawn").o;
    return view ? view : local_player_;
}

bool World::owned_by(Object* actor, Object* owner) {
    for (int depth = 0; actor && depth < 64; ++depth, actor = prop(actor, "Owner").o)
        if (actor == owner) return true;
    return false;
}

// Unreal's AActor::PlayerCanSeeMe / TestCanSeeMe: some player's view target
// is the actor, or the actor is close enough for its size (distance squared
// under 100000 x (its larger collision size + 3.6)) with a clear line from
// the view target's eyes.
bool World::player_can_see(Object* a) {
    static Class* player_controller = nullptr;
    if (!player_controller) player_controller = rt.find_class("Engine.PlayerController");
    const Vec at = vec_of(prop(a, "Location"));
    const float size = std::max(prop(a, "CollisionRadius").as_float(), prop(a, "CollisionHeight").as_float());
    for (Object* c : actors) {
        if (!player_controller || !c->is_a(player_controller) || prop(c, "bDeleteMe").as_bool() || !prop(c, "Player").o) continue;
        Object* view = prop(c, "ViewTarget").o;
        if (!view || prop(view, "bDeleteMe").as_bool()) view = prop(c, "Pawn").o;
        if (!view) continue;
        if (view == a) return true;
        Vec eye = vec_of(prop(view, "Location"));
        eye[2] += prop(view, "BaseEyeHeight").as_float();
        const float dx = at[0] - eye[0], dy = at[1] - eye[1], dz = at[2] - eye[2];
        if (dx * dx + dy * dy + dz * dz >= 100000.0f * (size + 3.6f)) continue;
        if (!trace_level(eye, at)) return true;
    }
    return false;
}

void register_navigation_natives(Runtime& rt) {
    auto reg = [&](const char* cls, const char* name, NativeFn fn) { rt.register_native(cls, name, std::move(fn)); };
    reg("Actor", "PlayerCanSeeMe", [&rt](Frame&, Object* self, Args&, Value& r) {
        r = Value::boolean(rt.world && rt.world->player_can_see(self));
    });
    auto pawn_of = [&rt](Object* controller) -> Object* {
        Object* p = rt.prop(controller, "Pawn").o;
        return p && !rt.prop(p, "bDeleteMe").as_bool() ? p : nullptr;
    };
    auto reachable = [&rt](Object* pawn, const Vec& goal, float goal_radius, float goal_height) {
        return rt.world->walk_reachable(vec_of(rt.prop(pawn, "Location")), goal, rt.prop(pawn, "CollisionRadius").as_float(),
                                        rt.prop(pawn, "CollisionHeight").as_float(), goal_radius, goal_height);
    };
    reg("Controller", "actorReachable", [&rt, pawn_of, reachable](Frame&, Object* self, Args& a, Value& r) {
        Object* pawn = pawn_of(self);
        Object* goal = a[0]->o;
        r = Value::boolean(false);
        if (!rt.world || !pawn || !goal) return;
        r = Value::boolean(reachable(pawn, vec_of(rt.prop(goal, "Location")), rt.prop(goal, "CollisionRadius").as_float(),
                                     rt.prop(goal, "CollisionHeight").as_float()));
    });
    reg("Controller", "pointReachable", [&rt, pawn_of, reachable](Frame&, Object* self, Args& a, Value& r) {
        Object* pawn = pawn_of(self);
        r = Value::boolean(rt.world && pawn && reachable(pawn, vec_of(*a[0]), 0, 0));
    });
    reg("Controller", "FindPathToward", [&rt](Frame&, Object* self, Args& a, Value& r) {
        r = Value::object(rt.world && a[0]->o ? rt.world->find_path(self, a[0]->o, nullptr) : nullptr);
    });
    reg("Controller", "FindPathToIntercept", [&rt](Frame&, Object* self, Args& a, Value& r) {
        r = Value::object(rt.world && a[0]->o ? rt.world->find_path(self, a[0]->o, nullptr) : nullptr);
    });
    reg("Controller", "FindPathTo", [&rt](Frame&, Object* self, Args& a, Value& r) {
        const Vec goal = vec_of(*a[0]);
        r = Value::object(rt.world ? rt.world->find_path(self, nullptr, &goal) : nullptr);
    });
    // The nearest (by route) navigation point of a class.
    reg("Controller", "FindPathTowardNearest", [&rt](Frame&, Object* self, Args& a, Value& r) {
        r = Value::object(nullptr);
        Class* cls = a[0]->o ? a[0]->o->as_class : nullptr;
        Object* pawn = rt.prop(self, "Pawn").o;
        if (!rt.world || !cls || !pawn) return;
        const Vec at = vec_of(rt.prop(pawn, "Location"));
        Object* nearest = nullptr;
        float best = 1e30f;
        for (Object* x : rt.world->actors)
            if (x->is_a(cls) && !rt.prop(x, "bDeleteMe").as_bool())
                if (const float d = dist3d(at, vec_of(rt.prop(x, "Location"))); d < best) {
                    best = d;
                    nearest = x;
                }
        if (nearest) r = Value::object(rt.world->find_path(self, nearest, nullptr));
    });
    // A random navigation point the pawn has a route to (the route is in
    // RouteCache); returns the destination itself.
    reg("Controller", "FindRandomDest", [&rt](Frame&, Object* self, Args&, Value& r) {
        r = Value::object(nullptr);
        if (!rt.world) return;
        Class* nav_class = rt.find_class("Engine", "NavigationPoint");
        std::vector<Object*> nodes;
        for (Object* x : rt.world->actors)
            if (nav_class && x->is_a(nav_class) && !rt.prop(x, "bDeleteMe").as_bool()) nodes.push_back(x);
        for (int tries = 0; tries < 8 && !nodes.empty(); ++tries) {
            Object* pick = nodes[static_cast<std::size_t>(std::rand()) % nodes.size()];
            if (rt.world->find_path(self, pick, nullptr)) {
                r = Value::object(pick);
                return;
            }
        }
    });
    // MoveTo(NewDestination, optional ViewFocus, optional bShouldWalk)
    reg("Controller", "MoveTo", [&rt, pawn_of](Frame& f, Object* self, Args& a, Value&) {
        rt.prop(self, "bMoveToSuccess") = Value::boolean(false);
        Object* pawn = pawn_of(self);
        if (!rt.world || !pawn) return;
        rt.prop(self, "MoveTarget") = Value::object(nullptr);
        rt.prop(self, "Focus") = Value::object((f.omitted & 2) ? nullptr : a[1]->o);
        if (!(f.omitted & 4) && a[2]->as_bool() != rt.prop(pawn, "bIsWalking").as_bool())
            rt.call(pawn, "SetWalking", {Value::boolean(a[2]->as_bool())});
        const Vec dest = vec_of(*a[0]);
        set_vec(rt.prop(self, "FocalPoint"), dest);
        rt.world->start_move(self, nullptr, dest, 0);
    });
    // MoveToward(NewTarget, optional ViewFocus, optional DestinationOffset,
    // optional bUseStrafing, optional bShouldWalk)
    reg("Controller", "MoveToward", [&rt, pawn_of](Frame& f, Object* self, Args& a, Value&) {
        rt.prop(self, "bMoveToSuccess") = Value::boolean(false);
        Object* pawn = pawn_of(self);
        Object* target = a[0]->o;
        if (!rt.world || !pawn || !target) return;
        rt.prop(self, "MoveTarget") = Value::object(target);
        rt.prop(self, "Focus") = Value::object((f.omitted & 2) || !a[1]->o ? target : a[1]->o);
        if (!(f.omitted & 16) && a[4]->as_bool() != rt.prop(pawn, "bIsWalking").as_bool())
            rt.call(pawn, "SetWalking", {Value::boolean(a[4]->as_bool())});
        const float offset = (f.omitted & 4) ? 0.0f : std::max(0.0f, a[2]->as_float());
        rt.world->start_move(self, target, vec_of(rt.prop(target, "Location")), offset);
    });
    reg("Controller", "FinishRotation", [&rt, pawn_of](Frame&, Object* self, Args&, Value&) {
        if (rt.world && pawn_of(self)) self->latent_action = kLatentFinishRotation;
    });
    reg("Controller", "WaitForLanding", [&rt, pawn_of](Frame&, Object* self, Args&, Value&) {
        Object* pawn = pawn_of(self);
        if (rt.world && pawn && rt.prop(pawn, "Physics").as_int() == kPhysFalling) self->latent_action = kLatentWaitForLanding;
    });
    reg("Controller", "InLatentExecution", [](Frame&, Object* self, Args& a, Value& r) {
        r = Value::boolean(self->latent_action != 0 && self->latent_action == a[0]->as_int());
    });
    reg("Controller", "StopWaiting", [](Frame&, Object* self, Args&, Value&) {
        if (self->latent_action == kLatentWaitForLanding || self->latent_action == kLatentFinishRotation) self->latent_action = 0;
    });
    // Sight: a clear line from the pawn's eyes to the other actor.
    auto sees = [&rt, pawn_of](Object* self, Object* other) {
        Object* pawn = pawn_of(self);
        if (!rt.world || !other) return false;
        Vec eye = vec_of(rt.prop(pawn ? pawn : self, "Location"));
        if (pawn) eye[2] += rt.prop(pawn, "BaseEyeHeight").as_float();
        return !rt.world->trace(eye, vec_of(rt.prop(other, "Location")));
    };
    reg("Controller", "LineOfSightTo", [sees](Frame&, Object* self, Args& a, Value& r) { r = Value::boolean(sees(self, a[0]->o)); });
    reg("Controller", "CanSee", [sees](Frame&, Object* self, Args& a, Value& r) { r = Value::boolean(sees(self, a[0]->o)); });
    // Pawn.ReachedDestination(Goal): standing on or against it.
    reg("Pawn", "ReachedDestination", [&rt](Frame&, Object* self, Args& a, Value& r) {
        r = Value::boolean(false);
        Object* goal = a[0]->o;
        if (!goal) return;
        const Vec p = vec_of(rt.prop(self, "Location")), g = vec_of(rt.prop(goal, "Location"));
        const float reach = rt.prop(self, "CollisionRadius").as_float() + std::max(rt.prop(goal, "CollisionRadius").as_float(), 8.0f);
        const float up = rt.prop(self, "CollisionHeight").as_float() + rt.prop(goal, "CollisionHeight").as_float() + kMaxStepHeight;
        r = Value::boolean(dist2d(p, g) <= reach && std::fabs(p[2] - g[2]) <= up);
    });
}

}  // namespace lapifors::vm
