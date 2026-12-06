#pragma once

// Line traces and point tests against a level's BSP: the world collision the
// engine offers scripts (Trace, FastTrace) and movement. Zero-extent only:
// boxes (actors' collision cylinders) come later.

#include <cstdint>
#include <optional>

#include "unreal/model.h"

namespace lapifors::unreal {

struct BspHit {
    float time = 1;   // 0..1 along the segment
    Vec3 location{};
    Vec3 normal{};    // the surface's, facing back along the segment
    std::int32_t node = -1;  // a BSP hit: the node whose surface was hit
    std::uint32_t tag = 0;   // a triangle hit: the tag it was added with
};

// The first solid surface the segment from `start` to `end` meets, if any.
std::optional<BspHit> bsp_line_trace(const Model& model, const Vec3& start, const Vec3& end);

// Whether a point is inside solid geometry (outside the level's open space).
bool bsp_point_solid(const Model& model, const Vec3& point);

}  // namespace lapifors::unreal
