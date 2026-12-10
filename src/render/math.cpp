#include "render/types.h"

#include <cmath>

namespace lapifors::render {

Mat4 multiply(const Mat4& a, const Mat4& b) {
    Mat4 r;
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a.m[k * 4 + row] * b.m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    return r;
}

float unreal_fov_y(float fov_degrees, float aspect) {
    const float framed = aspect > 4.0f / 3.0f ? 4.0f / 3.0f : (aspect > 0 ? aspect : 1.0f);
    return 2.0f * std::atan(std::tan(fov_degrees * 3.14159265f / 360.0f) / framed);
}

Mat4 perspective(float fov_y, float aspect, float n, float f) {
    const float t = 1.0f / std::tan(fov_y / 2);
    Mat4 p;
    p.m = {t / aspect, 0, 0, 0, 0, t, 0, 0, 0, 0, f / (n - f), -1, 0, 0, n * f / (n - f), 0};
    return p;
}

namespace {
using V3 = std::array<float, 3>;
float dot(const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
}  // namespace

Mat4 unreal_view(const V3& eye, float yaw, float pitch) {
    // Camera axes in Unreal space.
    const V3 forward{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    const V3 right{-std::sin(yaw), std::cos(yaw), 0};
    const V3 up{-std::sin(pitch) * std::cos(yaw), -std::sin(pitch) * std::sin(yaw), std::cos(pitch)};
    // View space: x = right, y = up, looking down -z.
    Mat4 v;
    for (int i = 0; i < 3; ++i) {
        v.m[i * 4 + 0] = right[i];
        v.m[i * 4 + 1] = up[i];
        v.m[i * 4 + 2] = -forward[i];
        v.m[i * 4 + 3] = 0;
    }
    v.m[12] = -dot(right, eye);
    v.m[13] = -dot(up, eye);
    v.m[14] = dot(forward, eye);
    v.m[15] = 1;
    return v;
}

Mat4 unreal_transform(const V3& location, const V3& rotation, const V3& scale) {
    // Unreal's rotator: roll about X, then pitch about Y, then yaw about Z.
    const float sp = std::sin(rotation[0]), cp = std::cos(rotation[0]);
    const float sy = std::sin(rotation[1]), cy = std::cos(rotation[1]);
    const float sr = std::sin(rotation[2]), cr = std::cos(rotation[2]);
    const V3 x{cp * cy, cp * sy, sp};
    const V3 y{sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp};
    const V3 z{-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp};
    Mat4 t;
    for (int i = 0; i < 3; ++i) {
        t.m[0 + i] = x[i] * scale[0];
        t.m[4 + i] = y[i] * scale[1];
        t.m[8 + i] = z[i] * scale[2];
        t.m[12 + i] = location[i];
    }
    return t;
}

std::array<float, 3> transform_point(const Mat4& t, const std::array<float, 3>& p) {
    std::array<float, 3> r;
    for (int i = 0; i < 3; ++i) r[i] = t.m[i] * p[0] + t.m[4 + i] * p[1] + t.m[8 + i] * p[2] + t.m[12 + i];
    return r;
}

std::array<float, 3> transform_direction(const Mat4& t, const std::array<float, 3>& d) {
    std::array<float, 3> r;
    for (int i = 0; i < 3; ++i) r[i] = t.m[i] * d[0] + t.m[4 + i] * d[1] + t.m[8 + i] * d[2];
    return r;
}

}  // namespace lapifors::render
