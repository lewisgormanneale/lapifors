#include "unreal/bsp_trace.h"

#include <cmath>

namespace lapifors::unreal {

bool bsp_point_solid(const Model& model, const Vec3& point);

namespace {

// In an Unreal BSP the front of a node's plane is open space: a missing
// front child is an empty leaf, a missing back child a solid one.
constexpr float kEpsilon = 0.01f;

// Unreal's BSP checks keep an Outside flag going down the tree: the front of
// a CSG plane is outside (open space), its back inside (solid). A plane that
// is no CSG splitter (zone portals and other non-solid surfaces, NF_NotCsg;
// nodes with no polygon) leaves the flag as it was.
constexpr std::uint8_t kNodeNotCsg = 0x01, kNodeIsNew = 0x20;

bool node_is_csg(const BspNode& n) { return n.num_vertices > 0 && !(n.flags & (kNodeNotCsg | kNodeIsNew)); }

float side(const Plane& p, const Vec3& v) { return p[0] * v[0] + p[1] * v[1] + p[2] * v[2] - p[3]; }

Vec3 lerp(const Vec3& a, const Vec3& b, float t) {
    return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
}

Vec3 sub3(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 cross3(const Vec3& a, const Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
float dot3(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// Whether a point on a node's plane lies on one of the polygons in that
// plane (the node's own or a coplanar one), within `slack` units of it.
bool on_polygon(const Model& model, std::int32_t node, const Vec3& p, float slack) {
    int guard = 0;
    bool any_polygon = false;
    for (std::int32_t i = node; i >= 0 && static_cast<std::size_t>(i) < model.nodes.size() && ++guard < 4096;
         i = model.nodes[static_cast<std::size_t>(i)].coplanar) {
        const BspNode& n = model.nodes[static_cast<std::size_t>(i)];
        if (n.num_vertices < 3) continue;
        any_polygon = true;
        const Vec3 normal{n.plane[0], n.plane[1], n.plane[2]};
        bool inside = true;
        bool ok = true;
        // Convex polygon: the point is inside when it is on the same side of
        // every edge (either winding).
        int sign = 0;
        for (int k = 0; k < n.num_vertices && inside; ++k) {
            const std::size_t va = static_cast<std::size_t>(n.vert_pool + k);
            const std::size_t vb = static_cast<std::size_t>(n.vert_pool + (k + 1) % n.num_vertices);
            if (va >= model.verts.size() || vb >= model.verts.size()) {
                ok = false;
                break;
            }
            const std::size_t pa = static_cast<std::size_t>(model.verts[va].point), pb = static_cast<std::size_t>(model.verts[vb].point);
            if (pa >= model.points.size() || pb >= model.points.size()) {
                ok = false;
                break;
            }
            const Vec3 edge = sub3(model.points[pb], model.points[pa]);
            const float len = std::sqrt(dot3(edge, edge));
            if (len < 1e-4f) continue;
            // Distance of the point from the edge's line, inward positive for one winding.
            const float d = dot3(cross3(edge, sub3(p, model.points[pa])), normal) / len;
            if (std::fabs(d) <= slack) continue;
            const int sd = d > 0 ? 1 : -1;
            if (sign == 0) sign = sd;
            else if (sd != sign) inside = false;
        }
        if (!ok) return true;  // unreadable: trust the BSP
        if (inside) return true;
    }
    return !any_polygon;  // a plane with no polygons: trust the BSP
}

struct Tracer {
    const Model& model;
    Vec3 start, end;
    std::optional<BspHit> hit;
    int depth = 0;
    bool through_solid = false;  // solid space the segment is already in is not a hit

    // Traces the part of the segment between times t0 and t1 (points a and b)
    // through the subtree at `node`; true when it hit something.
    // `entry` is the normal of the last plane the segment crossed from its
    // front to its back: the surface a solid leaf further down was entered by
    // (entry_node is that plane's node).
    bool trace(std::int32_t node, bool outside, float t0, float t1, const Vec3& a, const Vec3& b, const Vec3& entry,
               std::int32_t entry_node) {
        if (node < 0) {
            if (outside) return false;
            // A solid leaf: the hit is where this piece begins (with no
            // normal when the segment started inside solid). Entering it
            // through a plane where the level has no polygon (an opening the
            // tree left closed, as in some doorways) is not a hit, as the
            // engine's own polygon-based collision would not see one.
            if (t0 > 0 && entry_node >= 0 && !on_polygon(model, entry_node, a, 1.0f)) return false;
            if (through_solid && (t0 <= 0 || entry_node < 0)) return false;
            hit = BspHit{t0, a, t0 > 0 ? entry : Vec3{0, 0, 0}, t0 > 0 ? entry_node : -1};
            return true;
        }
        if (++depth > 100000 || static_cast<std::size_t>(node) >= model.nodes.size()) return false;
        const BspNode& n = model.nodes[static_cast<std::size_t>(node)];
        const bool csg = node_is_csg(n);
        const float da = side(n.plane, a), db = side(n.plane, b);
        if (da >= -kEpsilon && db >= -kEpsilon) return trace(n.front, csg || outside, t0, t1, a, b, entry, entry_node);
        if (da < kEpsilon && db < kEpsilon) return trace(n.back, !csg && outside, t0, t1, a, b, entry, entry_node);
        // The segment crosses the plane: the near side first, then the far.
        const bool near_front = da >= 0;
        const float f = da / (da - db);
        const float tm = t0 + (t1 - t0) * f;
        const Vec3 mid = lerp(a, b, f);
        const bool near_outside = csg ? near_front : outside, far_outside = csg ? !near_front : outside;
        if (trace(near_front ? n.front : n.back, near_outside, t0, tm, a, mid, entry, entry_node)) return true;
        const std::int32_t far = near_front ? n.back : n.front;
        const Vec3 normal{n.plane[0], n.plane[1], n.plane[2]};
        const bool entering = csg && near_front;  // from open space into the plane's solid back
        if (far < 0 && !far_outside && entering) {
            // Into solid space through this plane: here is the surface,
            // unless the level has no polygon there (see above).
            if (!on_polygon(model, node, mid, 1.0f)) return false;
            hit = BspHit{tm, mid, normal, node};
            return true;
        }
        return trace(far, far_outside, tm, t1, mid, b, entering ? normal : entry, entering ? node : entry_node);
    }
};

}  // namespace

namespace {

}  // namespace

// The first polygon whose front the segment passes through, from every
// polygon in the level: for a segment that runs inside space the tree calls
// solid all the way (a floor under a doorway the tree left closed), where
// the tree has no plane to cross.
static std::optional<BspHit> polygon_scan(const Model& model, const Vec3& start, const Vec3& end) {
    std::optional<BspHit> best;
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        const BspNode& n = model.nodes[i];
        if (n.num_vertices < 3) continue;
        const float da = side(n.plane, start), db = side(n.plane, end);
        if (da < 0 || db >= 0) continue;  // must go from the front to the back
        const float t = da / (da - db);
        if (best && t >= best->time) continue;
        const Vec3 p = lerp(start, end, t);
        // This node's own polygon (coplanar ones are nodes of their own).
        bool inside = true;
        const Vec3 normal{n.plane[0], n.plane[1], n.plane[2]};
        int sign = 0;
        for (int k = 0; k < n.num_vertices && inside; ++k) {
            const std::size_t va = static_cast<std::size_t>(n.vert_pool + k);
            const std::size_t vb = static_cast<std::size_t>(n.vert_pool + (k + 1) % n.num_vertices);
            if (va >= model.verts.size() || vb >= model.verts.size()) { inside = false; break; }
            const std::size_t pa = static_cast<std::size_t>(model.verts[va].point), pb = static_cast<std::size_t>(model.verts[vb].point);
            if (pa >= model.points.size() || pb >= model.points.size()) { inside = false; break; }
            const Vec3 edge = sub3(model.points[pb], model.points[pa]);
            const float len = std::sqrt(dot3(edge, edge));
            if (len < 1e-4f) continue;
            const float d = dot3(cross3(edge, sub3(p, model.points[pa])), normal) / len;
            if (std::fabs(d) <= 1.0f) continue;
            const int sd = d > 0 ? 1 : -1;
            if (sign == 0) sign = sd;
            else if (sd != sign) inside = false;
        }
        if (inside) best = BspHit{t, p, normal, static_cast<std::int32_t>(i)};
    }
    return best;
}

std::optional<BspHit> bsp_line_trace(const Model& model, const Vec3& start, const Vec3& end, bool through_solid) {
    if (model.nodes.empty()) return std::nullopt;
    Tracer t{model, start, end, std::nullopt};
    t.through_solid = through_solid;
    t.trace(0, model.root_outside != 0, 0, 1, start, end, Vec3{0, 0, 0}, -1);
    // Started inside solid and crossed no surface the tree knows: look for
    // the level's polygons along the way instead.
    if (through_solid && !t.hit && bsp_point_solid(model, start)) return polygon_scan(model, start, end);
    return t.hit;
}

namespace {

// The tree's own answer, as Unreal's point and line checks keep it: going
// down, the front of a CSG plane is outside (open space) and its back inside
// (solid); a plane that is not a CSG splitter (a zone portal or other
// non-solid surface, flagged NF_NotCsg, or a node with no polygon) leaves the
// answer as it was. The walk starts from the model's RootOutside. `last` is
// the node whose missing child ended the walk.
bool tree_solid(const Model& model, const Vec3& point, std::int32_t& last) {
    std::int32_t node = 0;
    last = -1;
    bool outside = model.root_outside != 0;
    for (std::size_t steps = 0; steps <= model.nodes.size(); ++steps) {
        if (node < 0 || static_cast<std::size_t>(node) >= model.nodes.size()) return false;
        const BspNode& n = model.nodes[static_cast<std::size_t>(node)];
        const bool front = side(n.plane, point) >= 0;
        if (node_is_csg(n)) outside = front;
        const std::int32_t next = front ? n.front : n.back;
        if (next < 0) {
            last = node;
            return !outside;
        }
        node = next;
    }
    return false;
}

}  // namespace

bool bsp_point_solid(const Model& model, const Vec3& point) {
    std::int32_t last = -1;
    return tree_solid(model, point, last);
}

}  // namespace lapifors::unreal
