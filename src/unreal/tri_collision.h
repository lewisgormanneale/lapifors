#pragma once

// Line traces against loose triangles: the collision of a level's static
// meshes and terrain, which the BSP does not hold. Triangles are two-sided.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "unreal/bsp_trace.h"

namespace lapifors::unreal {

class TriangleCollision {
public:
    // `tag` comes back with a hit (e.g. which material the triangle has).
    // `owner` (0 for none) names what the triangle belongs to, so a trace can
    // leave out triangles whose owner no longer blocks.
    void add(const Vec3& a, const Vec3& b, const Vec3& c, std::uint32_t tag = 0, std::uint32_t owner = 0);
    // Sorts the triangles into a grid; call once after adding them.
    void build(float cell_size = 512);
    std::size_t size() const { return tris_.size(); }

    // The first triangle the segment meets, if any; the normal faces back
    // along the segment.
    std::optional<BspHit> line_trace(const Vec3& start, const Vec3& end,
                                     const std::function<bool(std::uint32_t)>& ignore_owner = {}) const;

private:
    struct Tri {
        Vec3 a, b, c;
        std::uint32_t tag = 0;
        std::uint32_t owner = 0;
        Vec3 lo, hi;  // its bounding box, to skip it quickly
    };
    std::vector<Tri> tris_;
    float cell_ = 512;
    float min_x_ = 0, min_y_ = 0;
    int nx_ = 0, ny_ = 0;
    std::vector<std::vector<std::uint32_t>> cells_;
    mutable std::vector<std::uint32_t> seen_;  // per triangle: the trace that last tested it
    mutable std::uint32_t stamp_ = 0;
};

}  // namespace lapifors::unreal
