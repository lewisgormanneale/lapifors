#pragma once

// Geometry and matrix types shared by the renderer and the scene builders.
// Nothing here needs a GPU.

#include <array>
#include <cstdint>

namespace lapifors::render {

struct Vertex {
    float position[3];
    float uv[2];
    std::uint8_t colour[4];  // RGBA tint
};

// A corner of a 2D triangle: pixels from the top left of the 2D layer.
struct Vertex2D {
    float position[2];
    float uv[2];
    std::uint8_t colour[4];  // RGBA tint
};

// How a 2D draw combines with what is under it (Unreal's render styles).
enum class Blend : std::uint8_t {
    Opaque,       // replaces
    Masked,       // replaces where the texture's alpha is at least half
    Translucent,  // src + dst * (1 - src)
    Modulated,    // src * dst * 2
    Alpha,        // by the texture's (and tint's) alpha
    Additive,     // src + dst
    Darken,       // dst * (1 - src): particle style PTDS_Darken
};

// Column-major 4x4 matrix.
struct Mat4 {
    std::array<float, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

Mat4 multiply(const Mat4& a, const Mat4& b);
// Perspective projection with depth 0..1 (vertical field of view in radians).
Mat4 perspective(float fov_y, float aspect, float near_plane, float far_plane);
// The vertical field of view (radians) for Unreal's horizontal FOVAngle
// (degrees). The game was made for 4:3 screens: wider ones keep 4:3's
// vertical view and see more at the sides ("Hor+"), instead of losing the
// top and bottom of the picture (cutscene faces at 16:9).
float unreal_fov_y(float fov_degrees, float aspect);
// View from `eye` in Unreal's coordinates (X forward, Y right, Z up), turned by
// yaw (about Z) and pitch (up), both in radians.
Mat4 unreal_view(const std::array<float, 3>& eye, float yaw, float pitch);
// Object-to-world transform for an Unreal actor: scale, then rotation (pitch,
// yaw, roll in radians), then translation.
Mat4 unreal_transform(const std::array<float, 3>& location, const std::array<float, 3>& rotation,
                      const std::array<float, 3>& scale);
// Applies the full transform to a point, or only its 3x3 part to a direction.
std::array<float, 3> transform_point(const Mat4& t, const std::array<float, 3>& p);
std::array<float, 3> transform_direction(const Mat4& t, const std::array<float, 3>& d);

}  // namespace lapifors::render
