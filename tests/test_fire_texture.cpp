// Unit tests for fire textures (no game data): the heat table, the two ways
// heat spreads, and sparks that give off others.

#include <cstdio>
#include <vector>

#include "unreal/fire_texture.h"

using lapifors::unreal::FireSettings;
using lapifors::unreal::FireTexture;
using lapifors::unreal::TextureInfo;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

TextureInfo fire(int size, std::uint8_t render_heat, bool rising, std::vector<std::array<std::uint8_t, 8>> sparks) {
    TextureInfo t;
    t.width = t.height = size;
    FireSettings f;
    f.render_heat = render_heat;
    f.rising = rising;
    f.sparks_limit = 64;
    f.num_sparks = static_cast<int>(sparks.size());
    f.sparks = std::move(sparks);
    t.fire = f;
    return t;
}

std::vector<std::uint8_t> grey() {
    std::vector<std::uint8_t> p(256 * 4);
    for (int i = 0; i < 256; ++i) p[i * 4] = p[i * 4 + 1] = p[i * 4 + 2] = static_cast<std::uint8_t>(i), p[i * 4 + 3] = 255;
    return p;
}

int lit(const FireTexture& f) {
    int n = 0;
    for (auto h : f.heat()) n += h != 0;
    return n;
}

}  // namespace

int main() {
    // A Pulse spark (type 2) at (8, 8) with heat 255 in a slow fire with
    // RenderHeat 255: the table keeps the average plus one, so heat spreads
    // to its neighbours and stays.
    {
        FireTexture f(fire(16, 255, false, {{2, 255, 8, 8, 0, 0, 0, 0}}), grey());
        f.constant_time_tick();
        check(f.heat()[8 * 16 + 8] > 0, "pulse spark heats its cell");
        for (int i = 0; i < 10; ++i) f.constant_time_tick();
        check(lit(f) > 1, "heat spreads from the pulse spark");
    }
    // RenderHeat equal to the stored OldRenderHeat (0 and 0) leaves the
    // table empty, as Fire.dll's PostLoad does: everything cools at once.
    {
        FireTexture f(fire(16, 0, false, {{2, 255, 8, 8, 0, 0, 0, 0}}), grey());
        for (int i = 0; i < 5; ++i) f.constant_time_tick();
        check(lit(f) == 0, "an untouched render table leaves the texture dark");
    }
    // Rising fire carries heat upwards: a Burn row at the bottom heats rows
    // above it.
    {
        std::vector<std::array<std::uint8_t, 8>> sparks;
        for (std::uint8_t x = 0; x < 16; ++x) sparks.push_back({2, 255, x, 15, 0, 0, 0, 0});
        FireTexture f(fire(16, 255, true, sparks), grey());
        for (int i = 0; i < 20; ++i) f.constant_time_tick();
        check(f.heat()[2 * 16 + 8] > 0, "rising fire reaches the top rows");
    }
    // A Wheel spark (26) gives off one moving spark (0x27) a frame until the
    // limit; they die after C frames.
    {
        FireTexture f(fire(32, 200, false, {{26, 255, 16, 16, 0, 40, 8, 16}}), grey());
        for (int i = 0; i < 30; ++i) f.constant_time_tick();
        check(lit(f) > 3, "a wheel spark draws a trail");
        const auto serial = f.serial();
        f.tick(1.0f / 60);
        check(f.serial() != serial, "a tick with no frame-rate limit draws a frame");
    }
    // MaxFrameRate 20: a 60 Hz tick draws on every third call or so.
    {
        TextureInfo t = fire(16, 255, false, {{2, 255, 8, 8, 0, 0, 0, 0}});
        t.fire->max_frame_rate = 20;
        t.fire->min_frame_rate = 10;
        FireTexture f(t, grey());
        const auto serial = f.serial();
        int frames = 0;
        for (int i = 0; i < 60; ++i) {
            const auto before = f.serial();
            f.tick(1.0f / 60);
            frames += f.serial() != before;
        }
        check(f.serial() != serial && frames >= 18 && frames <= 21, "frame-rate limits hold a 60 Hz tick to about 20 frames a second");
    }
    if (failures) return 1;
    std::printf("fire texture tests passed\n");
    return 0;
}
