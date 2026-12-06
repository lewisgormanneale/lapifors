#include "unreal/bsp_trace.h"

namespace lapifors::unreal {

namespace {

// In an Unreal BSP the front of a node's plane is open space: a missing
// front child is an empty leaf, a missing back child a solid one.
constexpr float kEpsilon = 0.01f;

float side(const Plane& p, const Vec3& v) { return p[0] * v[0] + p[1] * v[1] + p[2] * v[2] - p[3]; }

Vec3 lerp(const Vec3& a, const Vec3& b, float t) {
    return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
}

struct Tracer {
    const Model& model;
    Vec3 start, end;
    std::optional<BspHit> hit;
    int depth = 0;

    // Traces the part of the segment between times t0 and t1 (points a and b)
    // through the subtree at `node`; true when it hit something.
    // `entry` is the normal of the last plane the segment crossed from its
    // front to its back: the surface a solid leaf further down was entered by
    // (entry_node is that plane's node).
    bool trace(std::int32_t node, bool front_leaf, float t0, float t1, const Vec3& a, const Vec3& b, const Vec3& entry,
               std::int32_t entry_node) {
        if (node < 0) {
            if (front_leaf) return false;
            // A solid leaf: the hit is where this piece begins (with no
            // normal when the segment started inside solid).
            hit = BspHit{t0, a, t0 > 0 ? entry : Vec3{0, 0, 0}, t0 > 0 ? entry_node : -1};
            return true;
        }
        if (++depth > 100000 || static_cast<std::size_t>(node) >= model.nodes.size()) return false;
        const BspNode& n = model.nodes[static_cast<std::size_t>(node)];
        const float da = side(n.plane, a), db = side(n.plane, b);
        if (da >= -kEpsilon && db >= -kEpsilon) return trace(n.front, true, t0, t1, a, b, entry, entry_node);
        if (da < kEpsilon && db < kEpsilon) return trace(n.back, false, t0, t1, a, b, entry, entry_node);
        // The segment crosses the plane: the near side first, then the far.
        const bool near_front = da >= 0;
        const float f = da / (da - db);
        const float tm = t0 + (t1 - t0) * f;
        const Vec3 mid = lerp(a, b, f);
        if (trace(near_front ? n.front : n.back, near_front, t0, tm, a, mid, entry, entry_node)) return true;
        const std::int32_t far = near_front ? n.back : n.front;
        const Vec3 normal{n.plane[0], n.plane[1], n.plane[2]};
        if (far < 0 && near_front) {
            // Into solid space through this plane: here is the surface.
            hit = BspHit{tm, mid, normal, node};
            return true;
        }
        return trace(far, !near_front, tm, t1, mid, b, near_front ? normal : entry, near_front ? node : entry_node);
    }
};

}  // namespace

std::optional<BspHit> bsp_line_trace(const Model& model, const Vec3& start, const Vec3& end) {
    if (model.nodes.empty()) return std::nullopt;
    Tracer t{model, start, end, std::nullopt};
    t.trace(0, true, 0, 1, start, end, Vec3{0, 0, 0}, -1);
    return t.hit;
}

bool bsp_point_solid(const Model& model, const Vec3& point) {
    std::int32_t node = 0;
    for (std::size_t steps = 0; steps <= model.nodes.size(); ++steps) {
        if (node < 0 || static_cast<std::size_t>(node) >= model.nodes.size()) return false;
        const BspNode& n = model.nodes[static_cast<std::size_t>(node)];
        const bool front = side(n.plane, point) >= 0;
        const std::int32_t next = front ? n.front : n.back;
        if (next < 0) return !front;
        node = next;
    }
    return false;
}

}  // namespace lapifors::unreal
