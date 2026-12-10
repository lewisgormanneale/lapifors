// Unit tests for turning particles into camera-facing quads (no game data).

#include <cmath>
#include <cstdio>
#include <vector>

#include "render/types.h"
#include "vm/particles.h"

using lapifors::vm::ParticleDraw;
using lapifors::vm::ParticleSprite;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

bool near(float a, float b) { return std::fabs(a - b) <= 1e-3f; }

}  // namespace

int main() {
    // Field of view: 90 degrees across a 4:3 screen; a 16:9 screen keeps
    // 4:3's vertical view (2 atan(0.75) = 73.74 degrees).
    check(near(lapifors::render::unreal_fov_y(90, 4.0f / 3.0f) * 57.29578f, 73.7398f), "4:3 vertical FOV for 90 across");
    check(near(lapifors::render::unreal_fov_y(90, 16.0f / 9.0f), lapifors::render::unreal_fov_y(90, 4.0f / 3.0f)), "16:9 keeps 4:3's vertical FOV");
    check(near(lapifors::render::unreal_fov_y(90, 1.0f) * 57.29578f, 90), "a square screen keeps the horizontal FOV");
    // Looking along +X: right is +Y, up is +Z.
    std::array<float, 3> right{}, up{};
    lapifors::vm::camera_axes(0, 0, right, up);
    check(near(right[1], 1) && near(up[2], 1), "camera axes for yaw 0, pitch 0");

    ParticleDraw d;
    d.capacity = 3;
    d.u_subdivisions = 2;
    d.v_subdivisions = 2;
    ParticleSprite p;
    p.location = {100, 0, 0};
    p.size = {10, 20, 10};
    p.colour = {1, 0.5f, 0, 1};
    p.subdivision = 3;  // bottom right quarter
    d.particles.push_back(p);
    std::vector<lapifors::render::Vertex> v;
    std::vector<std::uint32_t> idx;
    lapifors::vm::particle_quads(d, {0, 0, 0}, right, up, v, idx);
    check(v.size() == 12, "four vertices for every particle the emitter can have");
    check(idx.size() == 18, "two triangles for every particle");
    // The texture's first corner: back along right and down the screen, as
    // UE2's sprites take the camera's screen axes (Y down).
    check(near(v[0].position[0], 100) && near(v[0].position[1], -10) && near(v[0].position[2], -20), "first texture corner");
    check(near(v[2].position[1], 10) && near(v[2].position[2], 20), "opposite texture corner");
    check(near(v[0].uv[0], 0.5f) && near(v[0].uv[1], 0.5f) && near(v[2].uv[0], 1) && near(v[2].uv[1], 1),
          "texture coordinates of the subdivision");
    check(v[0].colour[0] == 255 && v[0].colour[1] == 128 && v[0].colour[2] == 0, "colour");
    bool collapsed = true;
    for (std::size_t i = 4; i < v.size(); ++i)
        collapsed = collapsed && v[i].position[0] == 0 && v[i].position[1] == 0 && v[i].position[2] == 0;
    check(collapsed, "unused quads have no area");
    if (failures == 0) std::printf("particle quads: all passed\n");
    return failures == 0 ? 0 : 1;
}
