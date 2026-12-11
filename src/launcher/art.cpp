#include "launcher/art.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <vector>

namespace lapifors::art {

namespace {

struct V2 {
    float x, y;
};
[[maybe_unused]] V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
V2 operator*(V2 a, float s) { return {a.x * s, a.y * s}; }
float dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
float len(V2 a) { return std::sqrt(dot(a, a)); }

struct C3 {
    float r, g, b;
};
C3 operator+(C3 a, C3 b) { return {a.r + b.r, a.g + b.g, a.b + b.b}; }
C3 operator*(C3 a, float s) { return {a.r * s, a.g * s, a.b * s}; }
C3 mix(C3 a, C3 b, float t) { return a * (1 - t) + b * t; }
constexpr C3 hex(std::uint32_t v) {
    return {static_cast<float>((v >> 16) & 255) / 255.0f, static_cast<float>((v >> 8) & 255) / 255.0f,
            static_cast<float>(v & 255) / 255.0f};
}

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
float smoothstep(float a, float b, float x) {
    const float t = clamp01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
float mixf(float a, float b, float t) { return a + (b - a) * t; }

// ---- signed distances (negative inside) ----

V2 rot(V2 p, float deg) {
    const float a = deg * 3.14159265f / 180.0f, c = std::cos(a), s = std::sin(a);
    return {c * p.x + s * p.y, -s * p.x + c * p.y};
}
float sd_circle(V2 p, V2 c, float r) { return len(p - c) - r; }
// An ellipse turned by `deg` (approximate distance, fine for shapes this round).
float sd_ellipse(V2 p, V2 c, V2 r, float deg = 0) {
    const V2 q = rot(p - c, deg);
    const float k = len({q.x / r.x, q.y / r.y});
    return (k - 1) * std::min(r.x, r.y);
}
float sd_capsule(V2 p, V2 a, V2 b, float ra, float rb) {
    const V2 pa = p - a, ba = b - a;
    const float h = clamp01(dot(pa, ba) / dot(ba, ba));
    return len(pa - ba * h) - mixf(ra, rb, h);
}
float sd_round_box(V2 p, V2 half, float r) {
    const V2 q{std::abs(p.x) - half.x + r, std::abs(p.y) - half.y + r};
    const V2 m{std::max(q.x, 0.0f), std::max(q.y, 0.0f)};
    return len(m) + std::min(std::max(q.x, q.y), 0.0f) - r;
}
float smin(float a, float b, float k) {
    const float h = clamp01(0.5f + 0.5f * (b - a) / k);
    return mixf(b, a, h) - k * h * (1 - h);
}
// ---- noise ----

std::uint32_t hash(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
float hash2(int x, int y, std::uint32_t seed = 0) {
    return static_cast<float>(hash(static_cast<std::uint32_t>(x) * 73856093U ^ static_cast<std::uint32_t>(y) * 19349663U ^ seed) &
                              0xffffff) /
           16777215.0f;
}
float vnoise(float x, float y, std::uint32_t seed = 0) {
    const int xi = static_cast<int>(std::floor(x)), yi = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(xi), fy = y - static_cast<float>(yi);
    const float ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
    const float a = hash2(xi, yi, seed), b = hash2(xi + 1, yi, seed);
    const float c = hash2(xi, yi + 1, seed), d = hash2(xi + 1, yi + 1, seed);
    return mixf(mixf(a, b, ux), mixf(c, d, ux), uy);
}
float fbm(float x, float y, int octaves, std::uint32_t seed = 0) {
    float sum = 0, amp = 0.5f, norm = 0;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * vnoise(x, y, seed + static_cast<std::uint32_t>(i) * 101U);
        norm += amp;
        x = x * 2.03f + 17.1f;
        y = y * 2.03f + 3.7f;
        amp *= 0.5f;
    }
    return sum / norm;
}

// ---- pixels ----

struct Canvas {
    Image img;
    explicit Canvas(int w, int h) {
        img.w = w;
        img.h = h;
        img.rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0);
    }
    void put(int x, int y, C3 c, float a) {
        std::uint8_t* p = &img.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(img.w) + static_cast<std::size_t>(x)) * 4];
        p[0] = static_cast<std::uint8_t>(std::lround(clamp01(c.r) * 255));
        p[1] = static_cast<std::uint8_t>(std::lround(clamp01(c.g) * 255));
        p[2] = static_cast<std::uint8_t>(std::lround(clamp01(c.b) * 255));
        p[3] = static_cast<std::uint8_t>(std::lround(clamp01(a) * 255));
    }
};

// Premultiplied colour + coverage, composited front to back is not needed:
// everything is painted back to front with `over`.
struct Px {
    C3 c{0, 0, 0};
    float a = 0;
    void over(C3 col, float alpha) {
        alpha = clamp01(alpha);
        c = c * (1 - alpha) + col * alpha;
        a = a + alpha * (1 - a);
    }
    void add(C3 col, float k) { c = c + col * k; }
};

float coverage(float d, float px) { return clamp01(0.5f - d / px); }

// ---- the rabbit ----

// A rabbit sitting up, side on, facing right: ears up together, a round
// haunch, the front paw straight down. Roughly fills [-0.6, 0.6] x [-0.95, 0.7].
float rabbit_shape(V2 p) {
    float d = sd_circle(p, {-0.15f, 0.30f}, 0.36f);                                // haunch
    d = smin(d, sd_ellipse(p, {0.04f, 0.14f}, {0.34f, 0.27f}, 35), 0.10f);         // body, leaning up
    d = smin(d, sd_circle(p, {0.22f, 0.04f}, 0.19f), 0.10f);                       // chest
    d = smin(d, sd_ellipse(p, {0.30f, -0.24f}, {0.20f, 0.155f}, -12), 0.08f);      // head
    d = smin(d, sd_circle(p, {0.44f, -0.18f}, 0.10f), 0.10f);                      // muzzle
    d = smin(d, sd_capsule(p, {0.17f, -0.34f}, {0.02f, -0.86f}, 0.10f, 0.07f), 0.05f);  // far ear
    d = smin(d, sd_capsule(p, {0.33f, -0.36f}, {0.33f, -0.90f}, 0.10f, 0.07f), 0.05f);  // near ear
    d = smin(d, sd_round_box(p - V2{0.0f, 0.57f}, {0.40f, 0.09f}, 0.09f), 0.10f);  // feet and front paw, one base
    d = smin(d, sd_capsule(p, {0.30f, 0.10f}, {0.33f, 0.55f}, 0.08f, 0.08f), 0.08f);
    d = smin(d, sd_circle(p, {-0.52f, 0.24f}, 0.09f), 0.05f);                      // tail
    return d;
}

// The emblem: a gold rabbit with a dark outline, in the manner of the game's
// spell shapes (one flat colour, a bold edge). `p` is in [-1, 1].
void paint_rabbit(Px& px, V2 p, float pix) {
    const C3 gold_hi = hex(0xFFE7A8), gold = hex(0xF0C25C), gold_lo = hex(0xC8902F), edge = hex(0x17120A);
    const V2 q = (p - V2{0.0f, 0.11f}) * (1 / 0.98f);
    const float qpix = pix / 0.98f;
    const float d = rabbit_shape(q);
    const float e = 0.045f;  // the outline
    px.over(edge, coverage(d - e, qpix));
    // Lit from above: lighter towards the top.
    const float shade = clamp01(0.5f + q.y * 0.45f);
    C3 g = mix(mix(gold_hi, gold, smoothstep(0.1f, 0.55f, shade)), gold_lo, smoothstep(0.6f, 1.0f, shade));
    px.over(g, coverage(d, qpix));
    // The line of the haunch.
    const float arc = std::abs(sd_circle(q, {-0.17f, 0.36f}, 0.25f)) - 0.016f;
    const float upper = smoothstep(0.0f, 0.06f, 0.40f - q.y) * smoothstep(-0.30f, -0.2f, q.x);
    px.over(edge, coverage(arc, qpix) * upper);
    // The eye.
    px.over(edge, coverage(sd_circle(q, {0.35f, -0.25f}, 0.04f), qpix));
}

// A rounded square as on macOS (824 of 1024), with a soft shadow below.
float tile_sd(V2 p) { return sd_round_box(p, {0.805f, 0.805f}, 0.36f); }
float tile_shadow(V2 p, float pix, float tile_cov) {
    const float shadow = sd_round_box(p - V2{0, 0.025f}, {0.805f, 0.805f}, 0.36f);
    (void)pix;
    return 0.45f * clamp01(1 - std::max(shadow, 0.0f) / 0.05f) * (1 - tile_cov);
}

}  // namespace

Image rabbit_icon(int size, bool app_tile) {
    Canvas cv(size, size);
    const float pix = 2.0f / static_cast<float>(size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const V2 p{(static_cast<float>(x) + 0.5f) * pix - 1, (static_cast<float>(y) + 0.5f) * pix - 1};
            Px px;
            if (app_tile) {
                const float tile = tile_sd(p);
                const float cov = coverage(tile, pix);
                px.over(hex(0x000000), tile_shadow(p, pix, cov));
                if (cov > 0) {
                    Px in;
                    // Night blue, a little lighter behind the rabbit.
                    in.over(mix(hex(0x1E2647), hex(0x0B0E1C), smoothstep(0.0f, 1.1f, len(p - V2{0.0f, -0.2f}))), 1);
                    paint_rabbit(in, p * 1.32f, pix * 1.32f);
                    in.add(hex(0xFFFFFF), 0.10f * coverage(std::abs(tile + 0.008f) - 0.005f, pix));
                    px.over(in.c, cov);
                }
            } else {
                paint_rabbit(px, p * 1.06f, pix * 1.06f);
                if (px.a > 0) px.c = px.c * (1 / px.a);
            }
            cv.put(x, y, px.c, px.a);
        }
    }
    return cv.img;
}

// ---------------------------------------------------------------------------
// Backdrops. Prisoner of Azkaban: a full moon over the moors. Chamber of
// Secrets: the sword of Gryffindor standing in a flooded stone chamber.
// Philosopher's Stone: the stone, glowing, at dusk.

namespace {

struct Theme {
    C3 sky_top, sky_mid, horizon;
    C3 moon, glow;
    V2 moon_pos;      // x as a fraction of width, y of height
    float moon_r;     // fraction of height; 0 for no moon
    C3 land, far, mist, cloud;
    float stars;      // 0..1
    std::uint32_t seed;
};

Theme theme_for(Scene s) {
    switch (s) {
        case Scene::Azkaban:
            return {hex(0x04060F), hex(0x10182E), hex(0x2C3654), hex(0xF1EEDF), hex(0x8C9CC8), {0.68f, 0.34f}, 0.165f,
                    hex(0x05060B), hex(0x0E1322), hex(0x5A6585), hex(0x707C9E), 0.9f, 3};
        case Scene::Stone:
            return {hex(0x0A0612), hex(0x2A1426), hex(0x7A3A2E), hex(0xFFF0D8), hex(0xC08060), {0, 0}, 0,
                    hex(0x0B0608), hex(0x1E0F16), hex(0x8A5048), hex(0x9A6058), 0.6f, 11};
        case Scene::Chamber:
            return {hex(0x020806), hex(0x0A1D19), hex(0x22443A), hex(0xE4F2E2), hex(0x6FD0A0), {0, 0}, 0,
                    hex(0x030806), hex(0x0A1914), hex(0x3E6A5A), hex(0x4A7A6A), 0, 29};
    }
    return theme_for(Scene::Azkaban);
}

// Signed distance to a polygon (negative inside), any shape.
float sd_polygon(V2 p, const V2* v, int n) {
    float d = dot(p - v[0], p - v[0]);
    float s = 1;
    for (int i = 0, j = n - 1; i < n; j = i, i++) {
        const V2 e = v[j] - v[i], w = p - v[i];
        const V2 b = w - e * clamp01(dot(w, e) / dot(e, e));
        d = std::min(d, dot(b, b));
        const bool c1 = p.y >= v[i].y, c2 = p.y < v[j].y, c3 = e.x * w.y > e.y * w.x;
        if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) s = -s;
    }
    return s * std::sqrt(d);
}

// ---- the sword ----

// Polished silver: dark to bright with how much a surface faces the light.
C3 silver(float lit) {
    lit = clamp01(lit);
    C3 c = mix(hex(0x1C2024), hex(0x8C949A), smoothstep(0.0f, 0.6f, lit));
    return mix(c, hex(0xF4F7F8), smoothstep(0.6f, 1.0f, lit));
}

// A cabochon ruby of radius r at c.
bool ruby(Px& px, V2 p, V2 c, V2 r, float pix) {
    const float d = sd_ellipse(p, c, r);
    const float cov = coverage(d, pix);
    if (cov <= 0) return false;
    px.over(hex(0x2A2E33), coverage(d - 0.012f, pix));  // the silver setting
    const V2 q{(p.x - c.x) / r.x, (p.y - c.y) / r.y};
    C3 col = mix(hex(0xE0303A), hex(0x400810), smoothstep(0.0f, 1.0f, len(q - V2{0.2f, 0.25f})));
    col = col + hex(0xFF8080) * (0.5f * std::exp(-len(q - V2{0.25f, 0.35f}) / 0.25f));          // light inside
    col = col + hex(0xFFFFFF) * (0.9f * coverage(sd_ellipse(q, {-0.35f, -0.4f}, {0.22f, 0.13f}, 30), pix / r.x));  // gleam
    px.over(col, cov);
    return true;
}

// The sword, point down. Local units: the pommel's top at y = -0.60, the
// guard at y = 0, the blade running down past y = 1.2.
void paint_sword(Px& px, V2 p, float pix, float floor_y, const Theme& t) {
    if (p.y > floor_y) return;  // the point is in the water
    // The blade, with a ridge down the middle: the left face catches the light.
    {
        const float y = p.y;
        const float hw = y < 1.05f ? mixf(0.058f, 0.044f, clamp01((y - 0.06f) / 1.0f)) : 0.044f * clamp01((1.25f - y) / 0.2f);
        const float d = std::max(std::abs(p.x) - hw, 0.04f - y);
        const float cov = coverage(d, pix);
        if (cov > 0) {
            const float s = p.x / std::max(hw, 1e-4f);  // -1..1 across
            const float along = 0.55f + 0.35f * std::sin(y * 3.2f + 0.8f) + 0.15f * std::sin(y * 11.0f);
            float lit = s < 0 ? 0.55f + 0.35f * along : 0.18f + 0.3f * along;
            lit += 0.5f * std::exp(-std::abs(s) / 0.06f);                      // the ridge
            lit += 0.35f * smoothstep(0.85f, 1.0f, std::abs(s)) * (s < 0 ? 1.0f : 0.4f);  // the edges
            C3 c = silver(lit) + t.glow * 0.04f;
            // An engraving down the left face: short cuts like lettering.
            if (s > -0.62f && s < -0.28f && y > 0.18f && y < 0.60f) {
                // Letters: each a few thin strokes in a cell, with gaps between words.
                const int cell = static_cast<int>((y - 0.18f) / 0.03f);
                const float fy = std::fmod(y - 0.18f, 0.03f) / 0.03f;
                if (cell % 7 != 6) {
                    const float fx = (s + 0.62f) / 0.34f;
                    float stroke = 1e9f;
                    for (int k = 0; k < 3; ++k) {
                        const V2 a{hash2(cell, 10 + k, 900), 0.15f + 0.7f * hash2(cell, 20 + k, 900)};
                        const V2 b{hash2(cell, 30 + k, 900), 0.15f + 0.7f * hash2(cell, 40 + k, 900)};
                        stroke = std::min(stroke, sd_capsule({fx, fy}, a, b, 0.05f, 0.05f));
                    }
                    c = c * (1 - 0.35f * coverage(stroke, pix * 12));
                }
            }
            px.over(c, cov);
        }
    }
    // The grip: silver worked in bands, round.
    {
        const float d = sd_round_box(p - V2{0.0f, -0.22f}, {0.042f, 0.23f}, 0.01f);  // from the pommel into the guard
        const float cov = coverage(d, pix);
        if (cov > 0) {
            const float s = clamp01(std::abs(p.x) / 0.042f);
            const float round = std::sqrt(clamp01(1 - s * s));
            const float bands = 0.5f + 0.5f * std::sin(p.y * 90 + std::sin(p.x * 60) * 2);
            const float lit = (0.25f + 0.6f * round) * (0.7f + 0.4f * bands) * (p.x < 0 ? 1.0f : 0.75f);
            px.over(silver(lit), cov);
        }
    }
    // The pommel, with a ruby set in it.
    {
        const float d = smin(sd_ellipse(p, {0.0f, -0.50f}, {0.075f, 0.085f}), sd_capsule(p, {0.0f, -0.46f}, {0.0f, -0.40f}, 0.035f, 0.05f), 0.02f);
        const float cov = coverage(d, pix);
        if (cov > 0) {
            const V2 q{p.x / 0.075f, (p.y + 0.50f) / 0.085f};
            const float lit = 0.35f + 0.55f * clamp01(-0.6f * q.x - 0.5f * q.y + 0.4f);
            px.over(silver(lit), cov);
        }
        ruby(px, p, {0.0f, -0.505f}, {0.045f, 0.055f}, pix);
    }
    // The guard: a bar with knobs at its ends, a block in the middle, rubies.
    {
        float d = sd_round_box(p - V2{0.0f, 0.02f}, {0.28f, 0.026f}, 0.018f);
        d = smin(d, sd_round_box(p - V2{0.0f, 0.03f}, {0.07f, 0.06f}, 0.02f), 0.02f);
        d = smin(d, sd_circle(p, {-0.30f, 0.02f}, 0.045f), 0.03f);
        d = smin(d, sd_circle(p, {0.30f, 0.02f}, 0.045f), 0.03f);
        const float cov = coverage(d, pix);
        if (cov > 0) {
            const float top = clamp01(0.5f - (p.y - 0.02f) / 0.06f);
            const float scroll = 0.5f + 0.5f * std::sin(p.x * 70) * std::sin(p.y * 70);
            const float lit = (0.3f + 0.55f * top) * (0.75f + 0.3f * scroll) * (p.x < 0 ? 1.0f : 0.8f);
            px.over(silver(lit), cov);
        }
        ruby(px, p, {-0.30f, 0.02f}, {0.026f, 0.026f}, pix);
        ruby(px, p, {0.30f, 0.02f}, {0.026f, 0.026f}, pix);
        ruby(px, p, {0.0f, 0.035f}, {0.024f, 0.03f}, pix);
    }
}

// ---- the chamber ----

// Stone walls, serpent-carved pillars, a flooded floor, green light.
struct Chamber {
    const Theme& t;
    float aspect, floor_v;
    V2 light;  // the light's centre

    float pillar(float X, float& local) const {
        const float xs[] = {0.22f, 0.50f, 0.93f};
        for (float u : xs) {
            const float cx = u * aspect, hw = 0.06f;
            if (std::abs(X - cx) < hw) {
                local = (X - cx) / hw;
                return 1;
            }
        }
        return 0;
    }

    C3 wall(float X, float v, float pix) const {
        // Blocks of stone with dark mortar.
        const float bh = 0.11f, bw = 0.21f;
        const float row = std::floor(v / bh);
        const float off = std::fmod(row, 2.0f) * bw * 0.5f;
        const float bx = (X + off) / bw, by = v / bh;
        const float fx = bx - std::floor(bx), fy = by - std::floor(by);
        const float mortar = std::min({fx * bw, (1 - fx) * bw, fy * bh, (1 - fy) * bh});
        const float shade = 0.7f + 0.5f * hash2(static_cast<int>(std::floor(bx)), static_cast<int>(row), t.seed + 600);
        const float grime = fbm(X * 14, v * 14, 5, t.seed + 610);
        C3 c = t.far * (0.5f + 0.7f * grime) * shade * 0.75f;
        c = c * (0.5f + 0.5f * smoothstep(0.0f, 0.008f, mortar - pix + 0.01f * (grime - 0.5f)));
        float local = 0;
        if (pillar(X, local) > 0) {
            // A round pillar, a carved serpent winding up it.
            const float nz = std::sqrt(clamp01(1 - local * local));
            C3 p = t.far * (1.3f + 0.8f * fbm(X * 25, v * 25, 4, t.seed + 620));
            const float coil = std::sin(v * 18 + std::asin(std::clamp(local, -1.0f, 1.0f)) * 1.6f);
            const float band = smoothstep(0.35f, 0.75f, coil);
            const float groove = 1 - 0.6f * (smoothstep(0.15f, 0.35f, coil) - smoothstep(0.35f, 0.55f, coil));
            p = p * (0.55f + 0.6f * band) * groove;
            p = p * (0.25f + 0.75f * nz) * (0.6f + 0.6f * clamp01(-local * 0.8f + 0.4f));
            c = p;
        }
        const float dl = len(V2{X, v} - light);
        c = c + t.glow * (0.30f * std::exp(-dl / 0.32f));
        c = c * (0.2f + 0.8f * std::exp(-dl / 0.6f));
        c = c * (0.45f + 0.55f * smoothstep(0.0f, 0.5f, v));
        return c;
    }

    C3 floor(float X, float v, float pix) const {
        const float depth = v - floor_v;
        const float ripple = (fbm(X * 8, depth * 90 / (0.2f + depth * 4), 3, t.seed + 640) - 0.5f) * 0.025f * (0.3f + depth * 3);
        C3 refl = wall(X + ripple, floor_v - depth * 1.1f, pix * 2);
        C3 c = mix(t.land, refl, 0.55f - depth * 1.2f);
        const float dl = len(V2{X, v} - V2{light.x, floor_v + 0.03f});
        return c + t.glow * (0.12f * std::exp(-dl / 0.2f));
    }
};

// ---- the stone ----

// The stone: a rough lump of red crystal, broken into facets, lit from the
// upper left and glowing inside. About 1.1 wide.
struct Stone {
    static constexpr int kSides = 18, kCuts = 6;
    std::array<V2, kSides> outline{};
    std::array<V2, kCuts> cut_at{}, cut_n{};  // the breaks: a point on each and its normal

    Stone() {
        const float rot = -0.30f;
        for (int i = 0; i < kSides; ++i) {
            const float a = (static_cast<float>(i) + 0.45f * (hash2(i, 1, 83) - 0.5f)) * 2 * 3.14159265f / kSides;
            // Blunter at one end, a pointed break at the other, chips along the edge.
            const float r = (0.86f + 0.16f * hash2(i, 2, 83)) * (1 + 0.18f * std::cos(a)) * (i % 5 == 2 ? 0.9f : 1.0f);
            const V2 e{0.50f * r * std::cos(a), 0.30f * r * std::sin(a) * (1 - 0.15f * std::cos(a))};
            outline[static_cast<std::size_t>(i)] = {e.x * std::cos(rot) - e.y * std::sin(rot), e.x * std::sin(rot) + e.y * std::cos(rot)};
        }
        for (int i = 0; i < kCuts; ++i) {
            cut_at[static_cast<std::size_t>(i)] = {(hash2(i, 3, 85) - 0.5f) * 0.6f, (hash2(i, 4, 85) - 0.5f) * 0.3f};
            const float a = (static_cast<float>(i) + 0.6f * hash2(i, 5, 85)) * 3.14159265f / kCuts;
            cut_n[static_cast<std::size_t>(i)] = {std::cos(a), std::sin(a)};
        }
    }

    void paint(Px& px, V2 p, float pix) const {
        const float d = sd_polygon(p, outline.data(), kSides);
        // Glow round it.
        px.add(hex(0xFF2A18), 0.40f * std::exp(-std::max(d, 0.0f) / 0.18f));
        px.add(hex(0xFF7038), 0.18f * std::exp(-std::max(d, 0.0f) / 0.035f));
        const float cov = coverage(d, pix);
        if (cov <= 0) return;
        // Which facet: the stone is cut by straight breaks; a facet is the
        // region on one side or the other of each.
        int f = 0;
        float edge_d = 1e9f;
        for (int i = 0; i < kCuts; ++i) {
            const float side = dot(p - cut_at[static_cast<std::size_t>(i)], cut_n[static_cast<std::size_t>(i)]);
            if (side > 0) f |= 1 << i;
            edge_d = std::min(edge_d, std::abs(side));
        }
        const V2 tl{std::cos(hash2(f, 5, 84) * 6.2831f), std::sin(hash2(f, 5, 84) * 6.2831f)};
        // Facets up and to the left face the light; each brightens across itself.
        float light = 0.45f - 0.5f * p.x - 0.8f * p.y + 0.9f * (hash2(f, 6, 84) - 0.5f) + 0.5f * dot(p, tl);
        light = clamp01(light);
        const float inside = clamp01(-d / 0.2f);
        C3 c = mix(hex(0x30010A), hex(0xB8101C), smoothstep(0.0f, 0.8f, light));
        // Light passing through: an orange fire deep inside, strongest at the far side from the light.
        c = c + hex(0xFF4A1E) * (0.55f * inside * std::exp(-len(p - V2{0.10f, 0.05f}) / 0.22f));
        // Glassy fracture ripples on each face.
        c = c * (0.96f + 0.04f * std::sin(dot(p, tl) * 70 + static_cast<float>(f)));
        // Facet edges: thin bright lines where the light catches, dark where it doesn't.
        const float edge = smoothstep(0.006f, 0.0f, edge_d);
        c = mix(c, hex(0xFF9C90), 0.35f * edge * (0.4f + 0.6f * clamp01(-p.x - p.y + 0.5f)));
        // Specular glints on the facets turned to the light.
        c = c + hex(0xFFF0EC) * (0.85f * smoothstep(0.82f, 0.98f, light));
        // A darker rim, and a bright lip on the lit edge.
        c = c * (0.65f + 0.35f * smoothstep(0.0f, 0.04f, -d));
        c = c + hex(0xFFB0A0) * (0.35f * coverage(std::abs(d + 0.006f) - 0.003f, pix) * clamp01(-p.x * 2.5f - p.y * 2.5f + 0.2f));
        px.over(c, cov);
    }
};

struct Painter {
    const Theme& t;
    Scene scene;
    float aspect;
    float hz = 0.7f;      // where the land (or the chamber's floor) begins
    V2 at{0, 0};          // the subject's origin
    float scale = 0.3f;   // the subject's size in heights
    Stone stone;

    Painter(const Theme& th, Scene s, float a) : t(th), scene(s), aspect(a) {
        switch (s) {
            case Scene::Azkaban: hz = 0.72f, at = {a * th.moon_pos.x, th.moon_pos.y}, scale = 1; break;
            case Scene::Chamber: hz = 0.78f, at = {a * 0.70f, 0.34f}, scale = 0.42f; break;
            case Scene::Stone: hz = 0.72f, at = {a * 0.70f, 0.40f}, scale = 0.33f; break;
        }
    }

    C3 sky(float X, float v, float pix) const {
        const float s = clamp01(v / hz);
        C3 c = mix(t.sky_top, t.sky_mid, smoothstep(0.0f, 0.6f, s));
        c = mix(c, t.horizon, smoothstep(0.45f, 1.0f, s) * smoothstep(0.45f, 1.0f, s));
        const V2 m{t.moon_pos.x * aspect, t.moon_pos.y};
        const float dm = t.moon_r > 0 ? len(V2{X, v} - m) : 10.0f;
        if (t.moon_r > 0) c = c + t.glow * (0.30f * std::exp(-std::max(dm - t.moon_r, 0.0f) / 0.09f) + 0.18f * std::exp(-dm / 0.5f));
        // Stars, fading towards the horizon and near the moon.
        {
            const float cell = 0.008f;
            const int cx = static_cast<int>(std::floor(X / cell)), cy = static_cast<int>(std::floor(v / cell));
            if (hash2(cx, cy, t.seed + 21) > 1 - 0.06f * t.stars) {
                const V2 sc{(static_cast<float>(cx) + 0.2f + 0.6f * hash2(cx, cy, t.seed + 22)) * cell,
                            (static_cast<float>(cy) + 0.2f + 0.6f * hash2(cx, cy, t.seed + 23)) * cell};
                const float r = 0.0007f + 0.0016f * hash2(cx, cy, t.seed + 24) * hash2(cx, cy, t.seed + 25);
                const float tw = 0.4f + 0.6f * hash2(cx, cy, t.seed + 26);
                const float star = tw * coverage(len(V2{X, v} - sc) - r, std::max(pix, 0.0008f)) * (1 - smoothstep(0.35f, 0.95f, s)) *
                                   smoothstep(t.moon_r + 0.02f, t.moon_r + 0.2f, dm);
                c = c + hex(0xF0F0FF) * star;
            }
        }
        // Thin clouds.
        const float n = fbm(X * 2.2f + 3.0f, v * 7.0f, 5, t.seed + 40);
        const float band = smoothstep(0.55f, 0.8f, n) * smoothstep(0.05f, 0.25f, s) * (1 - smoothstep(0.85f, 1.0f, s));
        const C3 cloud = mix(t.sky_mid * 1.3f, t.cloud, 0.4f + 0.6f * std::exp(-dm / 0.3f));
        c = mix(c, cloud, band * 0.5f);
        // The moon: its seas, a few craters, darker towards the limb.
        const float disc = t.moon_r > 0 ? coverage(dm - t.moon_r, pix) : 0.0f;
        if (disc > 0) {
            const V2 q = (V2{X, v} - m) * (1 / t.moon_r);
            const float limb = std::sqrt(clamp01(1 - dot(q, q)));
            const float seas = smoothstep(0.50f, 0.66f, fbm(q.x * 1.8f + 4, q.y * 1.8f + 1, 5, t.seed + 60)) *
                               (0.75f + 0.25f * fbm(q.x * 6, q.y * 6, 3, t.seed + 63));
            float crater = 0;
            for (int i = 0; i < 9; ++i) {
                const V2 cc{(hash2(i, 1, 61) - 0.5f) * 1.5f, (hash2(i, 2, 61) - 0.5f) * 1.5f};
                const float cr = 0.04f + 0.08f * hash2(i, 3, 61);
                const float dc = len(q - cc) - cr;
                crater += 0.10f * (smoothstep(0.02f, -0.02f, dc) - 0.6f * smoothstep(0.03f, 0.0f, std::abs(dc + 0.015f)));
            }
            C3 mc = t.moon * (1.0f - 0.20f * seas - 0.6f * crater + 0.05f * (fbm(q.x * 12, q.y * 12, 3, t.seed + 62) - 0.5f));
            mc = mc * (0.82f + 0.18f * limb);
            c = mix(c, mc, disc);
            c = mix(c, t.cloud * 0.8f, band * disc * 0.15f);  // wisps across it
        }
        return c;
    }

    C3 paint(float X, float v, float pix) const {
        C3 c;
        Px px;
        px.a = 1;
        if (scene == Scene::Chamber) {
            const Chamber room{t, aspect, hz, {at.x - 0.06f, 0.30f}};
            const V2 q = (V2{X, v} - at) * (1 / scale);
            const float qpix = pix / scale;
            const float floor_y = (hz - at.y) / scale;
            if (v < hz) {
                px.c = room.wall(X, v, pix);
                // A shaft of light from above onto the sword.
                const float shaft = std::exp(-std::pow((X - at.x) / (0.06f + 0.18f * v), 2.0f)) * (1 - smoothstep(0.2f, hz, v) * 0.5f);
                px.c = px.c + hex(0xC8E8D8) * (0.07f * shaft);
                if (std::abs(q.x) < 0.4f && q.y > -0.7f) paint_sword(px, q, qpix, floor_y, t);
            } else {
                px.c = room.floor(X, v, pix);
                // The sword's reflection, rippled and dim.
                const float ripple = (fbm(X * 8, (v - hz) * 90, 3, t.seed + 640) - 0.5f) * 0.02f;
                const V2 rq{(X + ripple - at.x) / scale, floor_y - (v - hz) / scale};
                if (std::abs(rq.x) < 0.4f && rq.y > -0.7f) {
                    Px r;
                    r.c = px.c;
                    paint_sword(r, rq, qpix * 2, floor_y, t);
                    px.c = mix(px.c, r.c, 0.4f);
                }
            }
            c = px.c;
        } else {
            c = sky(X, v, pix);
            // Far hills, hazy, and mist over them.
            const float far = hz - 0.03f - 0.06f * fbm(X * 2.4f, 4.1f, 4, t.seed + 5);
            c = mix(c, mix(t.far, t.horizon, 0.25f), coverage(far - v, pix) * 0.95f);
            const float mist_n = fbm(X * 3 + 9, v * 10, 4, t.seed + 100);
            c = mix(c, t.mist, clamp01(smoothstep(0.4f, 0.8f, mist_n) * std::exp(-std::abs(v - hz + 0.02f) / 0.05f) * 0.55f));
            // Near ground, lit along its top edge.
            const float g = hz + 0.01f * (fbm(X * 7, 1.3f, 3, t.seed) - 0.5f);
            C3 land = t.land * (1.0f + 0.6f * fbm(X * 40, v * 40, 3, t.seed + 70));
            land = land + t.glow * (0.10f * std::exp(-std::max(v - g, 0.0f) / 0.006f));
            c = mix(c, land, coverage(g - v, pix));
            if (scene == Scene::Stone) {
                px.c = c;
                stone.paint(px, (V2{X, v} - at) * (1 / scale), pix / scale);
                c = px.c;
            }
            // Low mist in front.
            const float near_mist = smoothstep(0.45f, 0.85f, fbm(X * 2 + 4, v * 6, 4, t.seed + 130)) * smoothstep(hz - 0.02f, hz + 0.1f, v);
            c = mix(c, t.mist * 0.55f, clamp01(near_mist * 0.35f));
        }

        // Shade the bottom and the left for the launcher's text.
        const float u = X / aspect;
        c = c * (1 - 0.55f * smoothstep(0.6f, 1.0f, v));
        c = c * (1 - 0.40f * (1 - smoothstep(0.0f, 0.5f, u)));
        const float vig = len(V2{(u - 0.6f) * 1.3f, (v - 0.4f) * 1.1f});
        c = c * (1 - 0.35f * smoothstep(0.45f, 1.0f, vig));
        return c;
    }
};

}  // namespace

Image backdrop(Scene scene, int w, int h) {
    const Theme th = theme_for(scene);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    Painter painter(th, scene, aspect);
    Canvas cv(w, h);
    const float pix = 1.0f / static_cast<float>(h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float X = (static_cast<float>(x) + 0.5f) * pix, v = (static_cast<float>(y) + 0.5f) * pix;
            const C3 c = painter.paint(X, v, pix);
            // A little grain against banding.
            const float g = (hash2(x, y, 999) - 0.5f) / 255.0f * 1.5f;
            cv.put(x, y, {c.r + g, c.g + g, c.b + g}, 1);
        }
    }
    return cv.img;
}

Image game_icon(Scene scene, int size) {
    // The backdrop's square round the moon and the subject.
    const Theme th = theme_for(scene);
    const float aspect = 16.0f / 9.0f;
    Painter painter(th, scene, aspect);
    // The square round the subject: the moon, the sword's hilt and blade, the stone.
    const float span = scene == Scene::Azkaban ? 0.56f : scene == Scene::Chamber ? 0.62f : 0.48f;
    const float cx = painter.at.x;
    const float cy = scene == Scene::Chamber ? 0.42f : painter.at.y;
    const float x0 = cx - span / 2, y0 = cy - span / 2;
    Canvas cv(size, size);
    const float pix = 2.0f / static_cast<float>(size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const V2 p{(static_cast<float>(x) + 0.5f) * pix - 1, (static_cast<float>(y) + 0.5f) * pix - 1};
            const float tile = tile_sd(p);
            const float cov = coverage(tile, pix);
            Px px;
            px.over(hex(0x000000), tile_shadow(p, pix, cov));
            if (cov > 0) {
                const float u = (p.x + 0.805f) / 1.61f, v = (p.y + 0.805f) / 1.61f;
                const float spix = span / (static_cast<float>(size) * 0.805f);
                C3 c = painter.paint(x0 + u * span, y0 + v * span, spix);
                c = c * 1.3f;  // the backdrop is darkened for text; the icon is not
                c = c + hex(0xFFFFFF) * (0.10f * coverage(std::abs(tile + 0.008f) - 0.005f, pix));
                px.over(c, cov);
            }
            cv.put(x, y, px.c, px.a);
        }
    }
    return cv.img;
}

}  // namespace lapifors::art
