#include "launcher/art.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace lapifors::art {

namespace {

struct V2 {
    float x, y;
};
V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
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
// A four-pointed sparkle (astroid) of radius r.
float sparkle(V2 p, V2 c, float r) {
    const V2 q = p - c;
    const float v = std::sqrt(std::abs(q.x) / r) + std::sqrt(std::abs(q.y) / r);
    return clamp01(1 - v) * clamp01(1 - v) + 0.35f * std::exp(-len(q) / (r * 0.35f));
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

// A hare in mid-leap, facing right, about 1.1 wide; y grows downward.
float rabbit_body(V2 p) {
    float d = sd_ellipse(p, {-0.02f, 0.04f}, {0.31f, 0.165f}, 18);
    d = smin(d, sd_circle(p, {-0.21f, 0.10f}, 0.165f), 0.06f);             // haunch
    d = smin(d, sd_circle(p, {0.17f, -0.05f}, 0.125f), 0.06f);             // chest
    d = smin(d, sd_ellipse(p, {0.31f, -0.16f}, {0.135f, 0.098f}, 12), 0.05f);  // head
    d = smin(d, sd_circle(p, {0.415f, -0.125f}, 0.058f), 0.035f);          // muzzle
    // Ears swept back over the shoulders.
    d = smin(d, sd_capsule(p, {0.25f, -0.22f}, {0.02f, -0.43f}, 0.052f, 0.03f), 0.03f);
    d = smin(d, sd_capsule(p, {0.28f, -0.24f}, {0.10f, -0.47f}, 0.045f, 0.026f), 0.03f);
    // Forelegs reaching forward.
    d = smin(d, sd_capsule(p, {0.19f, 0.04f}, {0.44f, 0.09f}, 0.042f, 0.026f), 0.04f);
    d = smin(d, sd_capsule(p, {0.15f, 0.08f}, {0.36f, 0.19f}, 0.038f, 0.024f), 0.04f);
    // Hind leg thrown back, long foot.
    d = smin(d, sd_capsule(p, {-0.27f, 0.17f}, {-0.43f, 0.27f}, 0.07f, 0.04f), 0.05f);
    d = smin(d, sd_capsule(p, {-0.42f, 0.27f}, {-0.64f, 0.27f}, 0.04f, 0.024f), 0.03f);
    d = smin(d, sd_circle(p, {-0.38f, -0.03f}, 0.07f), 0.04f);             // tail
    return d;
}

void paint_emblem(Px& px, V2 p, float pix, bool backing) {
    const C3 gold_hi = hex(0xFFF3C8), gold = hex(0xF2C35A), gold_lo = hex(0xB97A22);
    const C3 violet = hex(0x9A7CFF);

    if (backing) {
        // A dark disc so the emblem reads on any background.
        const float d = sd_circle(p, {0, 0}, 0.80f);
        C3 bg = mix(hex(0x2E2470), hex(0x0B0B22), smoothstep(0.0f, 0.85f, len(p - V2{0, -0.25f})));
        px.over(bg, coverage(d, pix));
    }

    // Starry speckle and a soft violet bloom in the middle.
    px.add(violet, 0.22f * std::exp(-len(p - V2{0.0f, 0.0f}) / 0.35f) * (backing || true ? 1.0f : 0.0f));
    {
        const float sx = (p.x + 1) * 40, sy = (p.y + 1) * 40;
        const int cx = static_cast<int>(std::floor(sx)), cy = static_cast<int>(std::floor(sy));
        const float h = hash2(cx, cy, 7);
        if (h > 0.93f && len(p) < 0.62f) {
            const V2 c{(static_cast<float>(cx) + hash2(cx, cy, 8)) / 40 - 1, (static_cast<float>(cy) + hash2(cx, cy, 9)) / 40 - 1};
            const float r = 0.004f + 0.006f * hash2(cx, cy, 10);
            px.add(hex(0xE8E4FF), 0.8f * coverage(sd_circle(p, c, r), pix));
        }
    }

    // Rings with rune ticks.
    const float r = len(p);
    const float ring = std::abs(r - 0.70f) - 0.028f;
    const float ring2 = std::abs(r - 0.615f) - 0.009f;
    float ticks = 1e9f;
    for (int i = 0; i < 16; ++i) {
        const float a = static_cast<float>(i) * 3.14159265f / 8.0f + 0.196f;
        const V2 c{0.657f * std::cos(a), 0.657f * std::sin(a)};
        ticks = std::min(ticks, i % 2 ? sd_circle(p, c, 0.013f)
                                      : sd_ellipse(p, c, {0.024f, 0.009f}, -a * 180 / 3.14159265f + 90));
    }
    const float rings = std::min(std::min(ring, ring2), ticks);
    const C3 ring_col = mix(gold_hi, gold_lo, clamp01(0.5f + p.y * 0.7f - p.x * 0.2f));
    px.add(gold, 0.35f * std::exp(-std::max(rings, 0.0f) / 0.03f) * 0.5f);
    px.over(ring_col, coverage(rings, pix));

    // Sparkle trail curling up behind the hare, like a spell's wake.
    for (int i = 0; i < 26; ++i) {
        const float t = static_cast<float>(i) / 25.0f;
        const float a = (200.0f - 120.0f * t) * 3.14159265f / 180.0f;
        const float rr = 0.50f - 0.06f * t;
        const V2 c{rr * std::cos(a) - 0.02f, rr * std::sin(a) + 0.12f};
        const float size = 0.006f + 0.016f * (1 - t) * (0.6f + 0.4f * hash2(i, 3, 11));
        const float d = sd_circle(p, c, size);
        px.add(mix(gold_hi, violet, t * 0.7f), 0.9f * (1 - t * 0.6f) * coverage(d, pix) + 0.25f * (1 - t) * std::exp(-std::max(d, 0.0f) / 0.02f));
    }
    const std::array<std::array<float, 3>, 4> stars{{{-0.47f, -0.30f, 0.075f}, {0.49f, 0.33f, 0.05f}, {0.43f, -0.44f, 0.04f}, {-0.22f, 0.46f, 0.035f}}};
    for (const auto& s : stars) px.add(gold_hi, sparkle(p, {s[0], s[1]}, s[2]));

    // The hare: soft glow, gold body lit from the upper left, a dark eye.
    const V2 q = (p - V2{0.04f, 0.03f}) * (1 / 0.82f);
    const float qpix = pix / 0.82f;
    const float d = rabbit_body(q);
    px.add(hex(0xFFD27A), 0.55f * std::exp(-std::max(d, 0.0f) / 0.07f) * (d > 0 ? 1.0f : 0.0f));
    px.add(violet, 0.25f * std::exp(-std::max(d, 0.0f) / 0.18f) * (d > 0 ? 1.0f : 0.0f));
    const float shade = clamp01(0.5f + (q.y * 0.9f - q.x * 0.35f));
    C3 body = mix(gold_hi, gold, smoothstep(0.1f, 0.6f, shade));
    body = mix(body, gold_lo, smoothstep(0.55f, 1.0f, shade));
    // A darker rim inside the edge gives it form.
    body = mix(body, gold_lo, 0.55f * smoothstep(-0.035f, 0.0f, d));
    // Inner ear.
    const float ear_in = std::min(sd_capsule(q, {0.235f, -0.24f}, {0.06f, -0.41f}, 0.022f, 0.01f),
                                  sd_capsule(q, {0.27f, -0.26f}, {0.13f, -0.44f}, 0.018f, 0.009f));
    body = mix(body, hex(0xE59A6A), 0.7f * coverage(ear_in, qpix));
    px.over(body, coverage(d, qpix));
    const float eye = sd_circle(q, {0.335f, -0.185f}, 0.024f);
    px.over(hex(0x1A1440), coverage(eye, qpix));
    px.add(hex(0xFFFFFF), 0.9f * coverage(sd_circle(q, {0.342f, -0.193f}, 0.008f), qpix));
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
                // A rounded square as on macOS (824 of 1024, with a shadow below).
                const float tile = sd_round_box(p, {0.805f, 0.805f}, 0.36f);
                const float shadow = sd_round_box(p - V2{0, 0.025f}, {0.805f, 0.805f}, 0.36f);
                px.over(hex(0x000000), 0.45f * clamp01(1 - std::max(shadow, 0.0f) / 0.05f) * (1 - coverage(tile, pix)));
                const float cov = coverage(tile, pix);
                if (cov > 0) {
                    Px in;
                    C3 bg = mix(hex(0x3A2A86), hex(0x15123E), smoothstep(0.0f, 0.9f, len(p - V2{-0.1f, -0.45f})));
                    bg = mix(bg, hex(0x08081C), smoothstep(0.7f, 1.4f, len(p - V2{-0.1f, -0.45f})));
                    in.over(bg, 1);
                    paint_emblem(in, p * 1.08f, pix * 1.08f, false);
                    // A thin light edge.
                    in.add(hex(0xC9B6FF), 0.25f * coverage(std::abs(tile + 0.012f) - 0.006f, pix));
                    px.over(in.c, cov);
                }
            } else {
                paint_emblem(px, p * 1.2f, pix * 1.2f, true);
                // Glow outside the backing disc should not tint transparency.
                const float disc = coverage(sd_circle(p * 1.2f, {0, 0}, 0.80f), pix * 1.2f);
                px.a = disc;
                if (disc > 0) px.c = px.c * (1 / disc);
            }
            cv.put(x, y, px.c, px.a);
        }
    }
    return cv.img;
}

// ---------------------------------------------------------------------------
// Backdrops

namespace {

struct Theme {
    C3 sky_top, sky_mid, horizon;
    C3 moon, glow;
    V2 moon_pos;      // x as a fraction of width, y of height
    float moon_r;     // fraction of height
    float crescent;   // 0 = full moon; >0 shadows one side
    C3 hills, castle, window, mist, cloud, water;
    float stars;      // 0..1
    float window_rate;
    std::uint32_t seed;
};

Theme theme_for(Scene s) {
    switch (s) {
        case Scene::Azkaban:
            return {hex(0x050818), hex(0x141A44), hex(0x3B3F7C), hex(0xF4F0DE), hex(0x8E9BFF), {0.625f, 0.15f}, 0.062f, 0,
                    hex(0x0C0F26), hex(0x070818), hex(0xFFC870), hex(0x6C76B8), hex(0x8790C8), hex(0x0A0E2C),
                    1.0f, 0.30f, 3};
        case Scene::Stone:
            return {hex(0x140C2A), hex(0x4A2350), hex(0xE07A3E), hex(0xFFF2D0), hex(0xFFB060), {0.70f, 0.26f}, 0.05f, 0,
                    hex(0x24122A), hex(0x150A1C), hex(0xFFD27A), hex(0xC07850), hex(0xE09A6A), hex(0x25132E),
                    0.35f, 0.55f, 11};
        case Scene::Chamber:
            return {hex(0x020A08), hex(0x0A2620), hex(0x2B5A4A), hex(0xE6F5E6), hex(0x7DFFB8), {0.68f, 0.15f}, 0.06f, 0.62f,
                    hex(0x061512), hex(0x030C0A), hex(0x9CFFB0), hex(0x4A8C74), hex(0x4F8A78), hex(0x041512),
                    0.8f, 0.18f, 29};
    }
    return theme_for(Scene::Azkaban);
}

struct Tower {
    float x, w, top, roof;  // offsets from the castle's centre, in heights
};
constexpr Tower kTowers[] = {
    {-0.235f, 0.030f, 0.425f, 0.050f}, {-0.170f, 0.048f, 0.345f, 0.095f}, {-0.095f, 0.070f, 0.375f, 0.0f},
    {-0.040f, 0.032f, 0.300f, 0.075f}, {0.015f, 0.040f, 0.215f, 0.130f},  {0.075f, 0.060f, 0.335f, 0.080f},
    {0.135f, 0.034f, 0.290f, 0.090f},  {0.190f, 0.036f, 0.385f, 0.060f},  {0.250f, 0.028f, 0.430f, 0.045f},
};

struct Painter {
    const Theme& t;
    float aspect;
    float hz = 0.635f;  // horizon / waterline
    float castle_x;

    explicit Painter(const Theme& th, float a) : t(th), aspect(a), castle_x(a * 0.50f) {}

    float cliff_top(float X) const {
        const float dx = (X - castle_x) / 0.36f;
        return hz - 0.15f * std::exp(-dx * dx * dx * dx) + 0.012f * (fbm(X * 9, 1.3f, 3, t.seed) - 0.5f);
    }
    float ridge(float X) const { return hz - 0.035f - 0.07f * fbm(X * 2.2f, 4.1f, 4, t.seed + 5); }

    // 1 when (X, v) is inside the castle; `window` returns the lit-window amount.
    float castle(float X, float v, float pix, float& window) const {
        window = 0;
        const float x = X - castle_x;
        float inside = 0;
        // Curtain wall.
        if (x > -0.25f && x < 0.265f) inside = std::max(inside, coverage(0.455f - v + 0.004f * std::floor(std::fmod(std::abs(x) * 120, 2.0f)), pix));
        for (const Tower& tw : kTowers) {
            const float hw = tw.w / 2;
            const float dx = std::abs(x - tw.x);
            // Body.
            const float body = std::max(dx - hw, tw.top - v);
            float d = body;
            if (tw.roof > 0) {
                // Conical roof, slightly wider than the tower.
                const float rw = hw * 1.25f;
                const float yy = (tw.top - v) / tw.roof;  // 0 at eaves, 1 at the tip
                const float roof = std::max(dx - rw * (1 - yy), std::max(v - tw.top - 0.002f, tw.top - tw.roof - v));
                d = std::min(d, roof);
            } else {
                // Battlements.
                const float merlon = std::fmod((x - tw.x + hw) * 160, 2.0f) < 1.0f ? 0.008f : 0.0f;
                d = std::max(dx - hw, tw.top - merlon - v);
            }
            inside = std::max(inside, coverage(d, pix));
            // Windows: tall slits on a grid, some lit.
            if (body < 0 && v < 0.47f) {
                const float gx = (x - tw.x + hw) / tw.w * 3, gy = (v - tw.top) / 0.022f;
                const int cx = static_cast<int>(gx), cy = static_cast<int>(gy);
                const float fx = gx - static_cast<float>(cx), fy = gy - static_cast<float>(cy);
                if (cy >= 1 && fx > 0.38f && fx < 0.62f && fy > 0.2f && fy < 0.75f &&
                    hash2(cx + static_cast<int>(tw.x * 1000), cy, t.seed) < t.window_rate)
                    window = std::max(window, 0.6f + 0.4f * hash2(cx, cy, t.seed + 1));
            }
        }
        return inside;
    }

    C3 sky(float X, float v, float pix, float& star_out) const {
        star_out = 0;
        const float s = clamp01(v / hz);
        C3 c = mix(t.sky_top, t.sky_mid, smoothstep(0.0f, 0.6f, s));
        c = mix(c, t.horizon, smoothstep(0.45f, 1.0f, s) * smoothstep(0.45f, 1.0f, s));
        // Moon and its halo.
        const V2 m{t.moon_pos.x * aspect, t.moon_pos.y};
        const float dm = len(V2{X, v} - m);
        c = c + t.glow * (0.30f * std::exp(-dm / 0.10f) + 0.18f * std::exp(-dm / 0.35f));
        // Stars, fading towards the horizon and near the moon.
        {
            const float cell = 0.008f;
            const int cx = static_cast<int>(std::floor(X / cell)), cy = static_cast<int>(std::floor(v / cell));
            const float h = hash2(cx, cy, t.seed + 21);
            if (h > 1 - 0.06f * t.stars) {
                const V2 sc{(static_cast<float>(cx) + 0.2f + 0.6f * hash2(cx, cy, t.seed + 22)) * cell,
                            (static_cast<float>(cy) + 0.2f + 0.6f * hash2(cx, cy, t.seed + 23)) * cell};
                const float r = 0.0007f + 0.0016f * hash2(cx, cy, t.seed + 24) * hash2(cx, cy, t.seed + 25);
                const float tw = 0.4f + 0.6f * hash2(cx, cy, t.seed + 26);
                star_out = tw * coverage(len(V2{X, v} - sc) - r, std::max(pix, 0.0008f)) * (1 - smoothstep(0.35f, 0.95f, s)) *
                           smoothstep(0.08f, 0.25f, dm);
            }
        }
        c = c + hex(0xF0F0FF) * star_out;
        // Clouds: thin bands lit by the moon.
        const float n = fbm(X * 2.2f + 3.0f, v * 7.0f, 5, t.seed + 40);
        const float band = smoothstep(0.52f, 0.78f, n) * smoothstep(0.05f, 0.25f, s) * (1 - smoothstep(0.85f, 1.0f, s));
        const C3 cloud = mix(t.sky_mid * 1.3f, t.cloud, 0.5f + 0.5f * std::exp(-dm / 0.3f));
        c = mix(c, cloud, band * 0.55f);
        // The moon, in front of the clouds' far edge.
        const float disc = coverage(dm - t.moon_r, pix);
        if (disc > 0) {
            float lit = 1;
            if (t.crescent > 0) lit = coverage(-(len(V2{X, v} - (m + V2{-t.moon_r * t.crescent, -t.moon_r * 0.25f})) - t.moon_r * 0.95f), pix);
            const float mare = fbm(X * 22, v * 22, 4, t.seed + 60);
            C3 mc = t.moon * (0.90f + 0.10f * smoothstep(0.3f, 0.7f, mare));
            c = mix(c, mix(c * 1.1f, mc, lit), disc);
        }
        return c;
    }

    // Everything above the waterline.
    C3 above(float X, float v, float pix) const {
        float star = 0;
        C3 c = sky(X, v, pix, star);
        // Far ridge, hazy.
        const float r = coverage(ridge(X) - v, pix);
        c = mix(c, mix(t.hills, t.horizon, 0.35f), r * 0.9f);
        // Cliff with the castle on top.
        float window = 0;
        const float on_castle = castle(X, v, pix, window);
        const float cliff = coverage(cliff_top(X) - v, pix);
        const float solid = std::max(on_castle, cliff);
        C3 rock = mix(t.castle, t.hills, 0.4f + 0.3f * fbm(X * 30, v * 30, 3, t.seed + 70));
        c = mix(c, rock, solid);
        c = c + t.window * (window * on_castle * 1.1f);
        // Warm halo round the lit castle.
        const float cx = (X - castle_x) / 0.3f, cy = (v - 0.40f) / 0.12f;
        c = c + t.window * (0.05f * std::exp(-(cx * cx + cy * cy)) * (1 - solid));
        return c;
    }

    C3 paint(float X, float v, float pix) const {
        C3 c;
        if (v < hz) {
            c = above(X, v, pix);
        } else {
            // Lake: the scene mirrored, rippled and darkened.
            const float depth = (v - hz);
            const float ripple = (fbm(X * 6, depth * 120 / (0.3f + depth * 4), 3, t.seed + 80) - 0.5f) * 0.03f * (0.3f + depth * 3);
            const float mv = hz - depth * 1.0f;
            C3 refl = above(X + ripple, mv, pix * 2);
            c = mix(t.water, refl, 0.62f - depth * 0.9f);
            // Moon path.
            const float mx = t.moon_pos.x * aspect;
            const float glint = std::exp(-std::abs(X + ripple * 3 - mx) / (0.012f + depth * 0.10f)) *
                                smoothstep(0.45f, 0.75f, vnoise(X * 60, depth * 300 / (0.2f + depth * 6), t.seed + 90));
            c = c + t.moon * (glint * 0.55f * (1 - smoothstep(0.0f, 0.35f, depth)));
        }
        // Mist along the water and up the cliff.
        const float mist_n = fbm(X * 3 + 9, v * 10, 4, t.seed + 100);
        const float mist = smoothstep(0.42f, 0.8f, mist_n) * std::exp(-std::abs(v - hz + 0.01f) / 0.05f);
        c = mix(c, t.mist, clamp01(mist * 0.6f));

        // Foreground: a dark wooded bank on the left, pines against the sky.
        const float bank = 0.80f - 0.14f * std::exp(-std::pow(X / (0.55f * aspect * 0.55f), 2.0f)) +
                           0.02f * (fbm(X * 6, 0.5f, 3, t.seed + 110) - 0.5f);
        float trees = coverage(bank - v, pix);
        for (int i = 0; i < 14; ++i) {
            const float tx = (static_cast<float>(i) * 0.055f + 0.03f * hash2(i, 1, t.seed + 120)) * aspect * 0.6f;
            if (std::abs(X - tx) > 0.08f) continue;
            const float base = 0.80f - 0.14f * std::exp(-std::pow(tx / (0.55f * aspect * 0.55f), 2.0f));
            const float th = 0.10f + 0.12f * hash2(i, 2, t.seed + 120) * (1 - static_cast<float>(i) / 16.0f);
            const float top = base - th;
            if (v < top || v > base + 0.02f) continue;
            const float k = (v - top) / th;
            const float tiers = 0.65f + 0.35f * std::fmod(k * 4.0f, 1.0f);
            const float half = 0.028f * k * tiers + 0.002f;
            trees = std::max(trees, coverage(std::abs(X - tx) - half, pix));
        }
        c = mix(c, hex(0x020308) + t.hills * 0.3f, trees);

        // Shade the bottom and the left for the launcher's text.
        const float u = X / aspect;
        c = c * (1 - 0.55f * smoothstep(0.55f, 1.0f, v));
        c = c * (1 - 0.35f * (1 - smoothstep(0.0f, 0.45f, u)));
        const float vig = len(V2{(u - 0.55f) * 1.3f, (v - 0.45f) * 1.1f});
        c = c * (1 - 0.35f * smoothstep(0.45f, 1.0f, vig));
        return c;
    }
};

}  // namespace

Image backdrop(Scene scene, int w, int h) {
    const Theme th = theme_for(scene);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    Painter painter(th, aspect);
    Canvas cv(w, h);
    const float pix = 1.0f / static_cast<float>(h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float X = (static_cast<float>(x) + 0.5f) * pix, v = (static_cast<float>(y) + 0.5f) * pix;
            C3 c = painter.paint(X, v, pix);
            // A little grain against banding.
            const float g = (hash2(x, y, 999) - 0.5f) / 255.0f * 1.5f;
            cv.put(x, y, {c.r + g, c.g + g, c.b + g}, 1);
        }
    }
    return cv.img;
}

Image game_icon(Scene scene, int size) {
    // The backdrop at its usual 16:9 shape, but only the square around the
    // castle and the moon.
    const Theme th = theme_for(scene);
    const float aspect = 16.0f / 9.0f;
    Painter painter(th, aspect);
    const float x0 = painter.castle_x - 0.30f, y0 = 0.03f, span = 0.72f;
    Canvas cv(size, size);
    const float pix = 2.0f / static_cast<float>(size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const V2 p{(static_cast<float>(x) + 0.5f) * pix - 1, (static_cast<float>(y) + 0.5f) * pix - 1};
            const float tile = sd_round_box(p, {0.805f, 0.805f}, 0.36f);
            const float shadow = sd_round_box(p - V2{0, 0.025f}, {0.805f, 0.805f}, 0.36f);
            Px px;
            px.over(hex(0x000000), 0.45f * clamp01(1 - std::max(shadow, 0.0f) / 0.05f) * (1 - coverage(tile, pix)));
            const float cov = coverage(tile, pix);
            if (cov > 0) {
                // p in [-0.805, 0.805] maps onto the square of the scene.
                const float u = (p.x + 0.805f) / 1.61f, v = (p.y + 0.805f) / 1.61f;
                const float spix = span / (static_cast<float>(size) * 0.805f);
                C3 c = painter.paint(x0 + u * span, y0 + v * span, spix);
                // Undo the backdrop's darkening for text (the icon has none), a little.
                c = c * 1.25f;
                // Gold rim inside the edge.
                const float rim = std::abs(tile + 0.035f) - 0.012f;
                c = mix(c, hex(0xE8C77A), 0.9f * coverage(rim, pix));
                c = c + hex(0xC9B6FF) * (0.2f * coverage(std::abs(tile + 0.006f) - 0.004f, pix));
                px.over(c, cov);
            }
            cv.put(x, y, px.c, px.a);
        }
    }
    return cv.img;
}

}  // namespace lapifors::art
