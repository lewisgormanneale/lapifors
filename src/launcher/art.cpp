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
// Backdrops: a night sky and a moon behind each game's subject. Prisoner of
// Azkaban has a great black dog on a crag, Chamber of Secrets a serpent on a pillar,
// Philosopher's Stone the stone itself.

namespace {

struct Theme {
    C3 sky_top, sky_mid, horizon;
    C3 moon, glow;
    V2 moon_pos;      // x as a fraction of width, y of height
    float moon_r;     // fraction of height
    float crescent;   // 0 = full moon; >0 shadows one side
    C3 land, far, mist, cloud;
    float stars;      // 0..1
    std::uint32_t seed;
};

Theme theme_for(Scene s) {
    switch (s) {
        case Scene::Azkaban:
            return {hex(0x04060F), hex(0x10182E), hex(0x2C3654), hex(0xF1EEDF), hex(0x8C9CC8), {0.665f, 0.30f}, 0.175f, 0,
                    hex(0x05060B), hex(0x0E1322), hex(0x5A6585), hex(0x707C9E), 0.9f, 3};
        case Scene::Stone:
            return {hex(0x0A0612), hex(0x2A1426), hex(0x7A3A2E), hex(0xFFF0D8), hex(0xC08060), {0.82f, 0.17f}, 0.0f, 0,
                    hex(0x0B0608), hex(0x1E0F16), hex(0x8A5048), hex(0x9A6058), 0.6f, 11};
        case Scene::Chamber:
            return {hex(0x020806), hex(0x0A1D19), hex(0x22443A), hex(0xE4F2E2), hex(0x6FD0A0), {0.655f, 0.27f}, 0.16f, 0.55f,
                    hex(0x030806), hex(0x0A1914), hex(0x3E6A5A), hex(0x4A7A6A), 0.7f, 29};
    }
    return theme_for(Scene::Azkaban);
}

// ---- the black dog ----

// A great shaggy dog standing side on, facing left, head up. About 1.2 wide
// and 1 tall; its feet are at y = 0.45.
float dog_shape(V2 p, std::uint32_t seed) {
    float d = sd_capsule(p, {-0.22f, -0.01f}, {0.28f, -0.02f}, 0.17f, 0.15f);             // body
    d = smin(d, sd_circle(p, {-0.24f, 0.03f}, 0.18f), 0.06f);                              // deep chest
    d = smin(d, sd_circle(p, {0.28f, 0.0f}, 0.16f), 0.06f);                                // haunch
    d = smin(d, sd_capsule(p, {-0.28f, -0.05f}, {-0.42f, -0.27f}, 0.13f, 0.10f), 0.05f);   // neck
    d = smin(d, sd_ellipse(p, {-0.48f, -0.31f}, {0.12f, 0.10f}, 6), 0.04f);                // head
    d = smin(d, sd_capsule(p, {-0.55f, -0.29f}, {-0.69f, -0.245f}, 0.062f, 0.038f), 0.04f);  // muzzle
    d = smin(d, sd_capsule(p, {-0.43f, -0.38f}, {-0.40f, -0.49f}, 0.042f, 0.008f), 0.02f);   // ears
    d = smin(d, sd_capsule(p, {-0.48f, -0.39f}, {-0.48f, -0.50f}, 0.038f, 0.008f), 0.02f);
    d = smin(d, sd_capsule(p, {-0.28f, 0.12f}, {-0.30f, 0.42f}, 0.058f, 0.038f), 0.04f);   // forelegs
    d = smin(d, sd_capsule(p, {-0.16f, 0.12f}, {-0.15f, 0.42f}, 0.052f, 0.036f), 0.04f);
    d = smin(d, sd_capsule(p, {0.30f, 0.03f}, {0.36f, 0.22f}, 0.12f, 0.06f), 0.04f);      // hind legs
    d = smin(d, sd_capsule(p, {0.36f, 0.22f}, {0.32f, 0.42f}, 0.045f, 0.036f), 0.02f);
    d = smin(d, sd_capsule(p, {0.17f, 0.05f}, {0.22f, 0.24f}, 0.09f, 0.05f), 0.04f);
    d = smin(d, sd_capsule(p, {0.22f, 0.24f}, {0.20f, 0.42f}, 0.045f, 0.036f), 0.02f);
    for (float fx : {-0.30f, -0.15f, 0.32f, 0.20f})                                       // paws
        d = smin(d, sd_capsule(p, {fx, 0.425f}, {fx - 0.05f, 0.432f}, 0.036f, 0.03f), 0.02f);
    d = smin(d, sd_capsule(p, {0.42f, -0.08f}, {0.55f, 0.05f}, 0.055f, 0.045f), 0.03f);   // tail, hanging
    d = smin(d, sd_capsule(p, {0.55f, 0.05f}, {0.57f, 0.22f}, 0.045f, 0.018f), 0.03f);
    // Shaggy fur: fine hanging strands, longest under the belly, on the neck and the tail.
    const float strands = fbm(p.x * 70, p.y * 10, 3, seed + 200) - 0.5f;
    const float belly = smoothstep(0.08f, 0.16f, p.y) * (1 - smoothstep(0.24f, 0.30f, p.y)) * (p.x > -0.35f && p.x < 0.3f ? 1.0f : 0.0f);
    const float ruff = (p.x > -0.46f && p.x < -0.18f && p.y > -0.3f && p.y < 0.12f) ? 1.0f : 0.0f;
    const float tail = p.x > 0.42f ? 1.0f : 0.0f;
    const float shag = 0.008f + 0.03f * belly + 0.016f * ruff + 0.016f * tail;
    return d + strands * shag * 2.5f;
}

// ---- the basilisk ----

// A great serpent rearing up from its coils, head turned left, jaws open on
// its fangs. Local units: its coils lie on the floor at y = 0.55.
struct Serpent {
    std::vector<V2> pts;      // the spine, tail first
    std::vector<float> rad;   // its radius along the spine
};

V2 catmull(V2 a, V2 b, V2 c, V2 d, float t) {
    const float t2 = t * t, t3 = t2 * t;
    return (b * 2 + (c - a) * t + (a * 2 - b * 5 + c * 4 - d) * t2 + (b * 3 - a - c * 3 + d) * t3) * 0.5f;
}

Serpent make_serpent() {
    const V2 ctl[] = {{0.62f, 0.52f}, {0.40f, 0.58f}, {0.10f, 0.61f}, {-0.22f, 0.57f}, {-0.34f, 0.49f},
                      {-0.16f, 0.43f}, {0.14f, 0.44f}, {0.28f, 0.34f}, {0.24f, 0.14f}, {0.10f, -0.02f},
                      {0.06f, -0.18f}, {0.02f, -0.31f}, {-0.07f, -0.41f}, {-0.16f, -0.45f}};
    const int n = static_cast<int>(std::size(ctl));
    Serpent s;
    for (int i = 0; i + 1 < n; ++i) {
        const V2 a = ctl[std::max(i - 1, 0)], b = ctl[i], c = ctl[i + 1], d = ctl[std::min(i + 2, n - 1)];
        for (int k = 0; k < 10; ++k) s.pts.push_back(catmull(a, b, c, d, static_cast<float>(k) / 10));
    }
    s.pts.push_back(ctl[n - 1]);
    const std::size_t m = s.pts.size();
    for (std::size_t i = 0; i < m; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(m - 1);
        s.rad.push_back(0.012f + 0.068f * smoothstep(0.0f, 0.3f, t) - 0.014f * smoothstep(0.8f, 1.0f, t));
    }
    return s;
}

// The head, facing left: a long wedge of a skull with a heavy brow, the lower
// jaw dropped, two long fangs. About 0.3 long; the skull sits at (-0.20, -0.46).
float basilisk_head(V2 p) {
    float d = sd_ellipse(p, {-0.21f, -0.465f}, {0.10f, 0.068f}, 6);                         // skull
    d = smin(d, sd_capsule(p, {-0.24f, -0.475f}, {-0.45f, -0.445f}, 0.055f, 0.022f), 0.04f);  // upper jaw
    d = smin(d, sd_capsule(p, {-0.22f, -0.53f}, {-0.36f, -0.50f}, 0.026f, 0.012f), 0.025f);    // brow
    d = smin(d, sd_capsule(p, {-0.20f, -0.42f}, {-0.40f, -0.30f}, 0.036f, 0.014f), 0.03f);     // lower jaw
    // Fangs: two long ones from the upper jaw, short ones below.
    d = std::min(d, sd_capsule(p, {-0.405f, -0.425f}, {-0.40f, -0.35f}, 0.012f, 0.0015f));
    d = std::min(d, sd_capsule(p, {-0.345f, -0.43f}, {-0.338f, -0.37f}, 0.010f, 0.0015f));
    d = std::min(d, sd_capsule(p, {-0.36f, -0.34f}, {-0.365f, -0.385f}, 0.007f, 0.0015f));
    d = std::min(d, sd_capsule(p, {-0.30f, -0.37f}, {-0.302f, -0.405f}, 0.006f, 0.0015f));
    return d;
}

// Green light from the upper left, a little in front; the rest in shadow.
C3 serpent_lit(C3 base, V2 n, float nz, const Theme& t) {
    const float key = clamp01(-0.55f * n.x - 0.45f * n.y + 0.55f * nz);
    const float rim = std::pow(clamp01(1 - nz), 3.0f) * clamp01(0.3f - n.x);
    return base * (0.12f + 1.0f * key) + t.glow * (0.08f * key + 0.25f * rim);
}

void paint_serpent(Px& px, const Serpent& s, V2 p, float pix, const Theme& t, std::uint32_t seed) {
    const std::size_t m = s.pts.size();
    float best = 0;
    V2 normal{0, 0};
    float along = 0, across = 0;
    float under = 0;  // shade where a later coil lies over an earlier one
    for (std::size_t i = 0; i + 1 < m; ++i) {
        const V2 a = s.pts[i], b = s.pts[i + 1];
        const V2 pa = p - a, ba = b - a;
        const float h = clamp01(dot(pa, ba) / dot(ba, ba));
        const V2 c = a + ba * h;
        const float r = mixf(s.rad[i], s.rad[i + 1], h);
        const float dist = len(p - c) - r;
        const float cov = coverage(dist, pix);
        if (cov > 0) {
            best = std::max(best, cov);
            normal = (p - c) * (1 / std::max(r, 1e-4f));
            along = static_cast<float>(i) + h;
            const V2 side{-ba.y, ba.x};
            across = dot(p - c, side) / std::max(len(side) * r, 1e-6f);
            under = 0;
        } else if (best > 0 && static_cast<float>(i) > along + 12) {
            under = std::max(under, std::exp(-dist / 0.02f));
        }
    }
    const C3 skin = mix(hex(0x2E3A24), hex(0x4C5A34), fbm(p.x * 20, p.y * 20, 3, seed + 300));
    if (best > 0) {
        const float nz = std::sqrt(clamp01(1 - dot(normal, normal)));
        // Scales: a fine diamond lattice, and a paler belly along the inside.
        const float u = along * 1.6f, w = across * 4.0f;
        const float lattice = smoothstep(0.75f, 0.95f, std::max(std::abs(std::sin(u + w)), std::abs(std::sin(u - w))));
        C3 c = skin * (1 - 0.22f * lattice);
        c = mix(c, hex(0x6E6A44), 0.45f * smoothstep(0.55f, 0.95f, across));
        c = serpent_lit(c, normal, nz, t) * (1 - 0.55f * under);
        px.over(c, best);
    }
    // The head, scaled up round its skull so it is wider than the neck.
    const V2 hc{-0.20f, -0.46f};
    const float hs = 1.35f;
    const auto head = [&](V2 q) { return basilisk_head(hc + (q - hc) * (1 / hs)) * hs; };
    const float d = head(p);
    const float cov = coverage(d, pix);
    if (cov > 0) {
        const float e = 0.003f;
        const V2 g{head(p + V2{e, 0}) - d, head(p + V2{0, e}) - d};
        const float gl = std::max(len(g), 1e-6f);
        const float edge = smoothstep(-0.03f, 0.0f, d);
        const V2 n = V2{g.x / gl, g.y / gl} * edge;
        // Fangs are pale.
        const V2 hq = hc + (p - hc) * (1 / hs);
        const bool fang = hq.y > -0.43f && hq.y < -0.34f && hq.x < -0.29f && sd_capsule(hq, {-0.20f, -0.42f}, {-0.40f, -0.30f}, 0.036f, 0.014f) > 0;
        const C3 base = fang ? hex(0xD8D2B8) : skin;
        px.over(serpent_lit(base, n, 1 - edge, t), cov);
        // Inside the open mouth: dark.
    }
    // The eye: a narrow yellow slit under the brow.
    const V2 eye_c = hc + (V2{-0.27f, -0.49f} - hc) * hs;
    px.over(hex(0xE8D24A), coverage(sd_ellipse(p, eye_c, {0.022f, 0.007f}, 10), pix));
    px.add(hex(0xE8D24A), 0.25f * std::exp(-len(p - eye_c) / 0.02f));
}

// ---- the chamber ----

// The chamber: stone walls, serpent-carved pillars, a flooded floor, green light.
struct Chamber {
    const Theme& t;
    float aspect, floor_v;
    V2 light;  // the green glow's centre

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
            // The carving: a serpent's body winding round, raised from the stone.
            const float coil = std::sin(v * 18 + std::asin(std::clamp(local, -1.0f, 1.0f)) * 1.6f);
            const float band = smoothstep(0.35f, 0.75f, coil);
            const float groove = 1 - 0.6f * (smoothstep(0.15f, 0.35f, coil) - smoothstep(0.35f, 0.55f, coil));
            p = p * (0.55f + 0.6f * band) * groove;
            // Round: lit from the left, dark on the right.
            p = p * (0.25f + 0.75f * nz) * (0.6f + 0.6f * clamp01(-local * 0.8f + 0.4f));
            c = p;
        }
        // The green light, and darkness above.
        const float dl = len(V2{X, v} - light);
        c = c + t.glow * (0.30f * std::exp(-dl / 0.32f));
        c = c * (0.2f + 0.8f * std::exp(-dl / 0.6f));
        c = c * (0.45f + 0.55f * smoothstep(0.0f, 0.5f, v));
        return c;
    }

    C3 paint(float X, float v, float pix) const {
        if (v < floor_v) return wall(X, v, pix);
        // Flooded floor: the room mirrored in dark water.
        const float depth = v - floor_v;
        const float ripple = (fbm(X * 8, depth * 90 / (0.2f + depth * 4), 3, t.seed + 640) - 0.5f) * 0.025f * (0.3f + depth * 3);
        C3 refl = wall(X + ripple, floor_v - depth * 1.1f, pix * 2);
        C3 c = mix(t.land, refl, 0.55f - depth * 1.2f);
        const float dl = len(V2{X, v} - V2{light.x, floor_v + 0.03f});
        c = c + t.glow * (0.12f * std::exp(-dl / 0.2f));
        return c;
    }
};

// ---- the stone ----

// The stone: a rough-cut red stone about 1 across, its facets meeting at a
// point above the middle, glowing from inside.
void paint_gem(Px& px, V2 p, float pix) {
    constexpr int n = 9;
    V2 rim[n];
    for (int i = 0; i < n; ++i) {
        const float a = (static_cast<float>(i) + 0.35f * (hash2(i, 1, 77) - 0.5f)) * 2 * 3.14159265f / n - 1.5708f;
        const float r = 0.40f * (0.82f + 0.3f * hash2(i, 2, 77));
        rim[i] = {r * std::cos(a) * 0.9f, r * std::sin(a) * 1.12f};
    }
    const V2 table{-0.06f, -0.12f};
    // Distance to the outline (negative inside); the outline is star-shaped round `table`.
    float d = -1e9f;
    int facet = -1;
    for (int i = 0; i < n; ++i) {
        const V2 a = rim[i], b = rim[(i + 1) % n];
        const V2 e = b - a;
        const V2 nrm{e.y, -e.x};
        const float side = dot(p - a, nrm) / len(nrm);  // > 0 outside this edge
        // Inside the wedge table-a-b?
        const auto cross = [](V2 u, V2 v) { return u.x * v.y - u.y * v.x; };
        if (cross(a - table, p - table) >= 0 && cross(p - table, b - table) >= 0) {
            facet = i;
            d = side;
        }
    }
    if (facet < 0) d = 1;
    px.add(hex(0xFF2A18), 0.6f * std::exp(-std::max(d, 0.0f) / 0.22f));
    px.add(hex(0xFFA050), 0.3f * std::exp(-std::max(d, 0.0f) / 0.05f));
    const float cov = coverage(d, pix);
    if (cov <= 0 || facet < 0) return;
    const V2 mid = (rim[facet] + rim[(facet + 1) % n]) * 0.5f - table;
    const float facing = dot(mid * (1 / std::max(len(mid), 1e-4f)), V2{-0.6f, -0.8f});
    const float shade = clamp01(0.5f + 0.4f * facing + 0.25f * (hash2(facet, 3, 77) - 0.5f));
    C3 c = mix(hex(0x4A0410), hex(0xF03A2A), shade);
    c = c + hex(0xFFB070) * (0.55f * std::exp(-len(p - V2{0.04f, 0.10f}) / 0.15f));
    c = c + hex(0xFFE0D0) * (0.7f * coverage(sd_ellipse(p, {-0.15f, -0.24f}, {0.06f, 0.022f}, 35), pix));
    float edge = 1e9f;
    for (int i = 0; i < n; ++i) edge = std::min(edge, sd_capsule(p, table, rim[i], 0.003f, 0.003f));
    c = mix(c, hex(0xFFB8A0), 0.3f * coverage(edge, pix));
    // A darker rim gives it weight.
    c = c * (1 - 0.35f * smoothstep(-0.04f, 0.0f, d));
    px.over(c, cov);
}

struct Painter {
    const Theme& t;
    Scene scene;
    float aspect;
    float hz = 0.7f;      // where the land meets the sky
    V2 at{0, 0};          // the subject's origin
    float scale = 0.3f;   // the subject's size in heights
    Serpent serpent;

    Painter(const Theme& th, Scene s, float a) : t(th), scene(s), aspect(a) {
        switch (s) {
            case Scene::Azkaban: hz = 0.70f, at = {a * 0.70f, 0.425f}, scale = 0.30f; break;
            case Scene::Chamber: hz = 0.74f, at = {a * 0.70f, 0.44f}, scale = 0.50f; break;
            case Scene::Stone: hz = 0.72f, at = {a * 0.70f, 0.42f}, scale = 0.22f; break;
        }
        if (s == Scene::Chamber) serpent = make_serpent();
    }

    C3 sky(float X, float v, float pix) const {
        const float s = clamp01(v / hz);
        C3 c = mix(t.sky_top, t.sky_mid, smoothstep(0.0f, 0.6f, s));
        c = mix(c, t.horizon, smoothstep(0.45f, 1.0f, s) * smoothstep(0.45f, 1.0f, s));
        const V2 m{t.moon_pos.x * aspect, t.moon_pos.y};
        const float dm = len(V2{X, v} - m);
        if (t.moon_r > 0) c = c + t.glow * (0.28f * std::exp(-std::max(dm - t.moon_r, 0.0f) / 0.08f) + 0.16f * std::exp(-dm / 0.45f));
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
        // Thin clouds lit by the moon.
        const float n = fbm(X * 2.2f + 3.0f, v * 7.0f, 5, t.seed + 40);
        const float band = smoothstep(0.55f, 0.8f, n) * smoothstep(0.05f, 0.25f, s) * (1 - smoothstep(0.85f, 1.0f, s));
        const C3 cloud = mix(t.sky_mid * 1.3f, t.cloud, 0.4f + 0.6f * std::exp(-dm / 0.3f));
        c = mix(c, cloud, band * 0.5f);
        // The moon.
        const float disc = t.moon_r > 0 ? coverage(dm - t.moon_r, pix) : 0.0f;
        if (disc > 0) {
            float lit = 1;
            if (t.crescent > 0)
                lit = coverage(-(len(V2{X, v} - (m + V2{-t.moon_r * t.crescent, -t.moon_r * 0.25f})) - t.moon_r * 0.95f), pix);
            const float mare = fbm(X / t.moon_r * 3, v / t.moon_r * 3, 4, t.seed + 60);
            const C3 mc = t.moon * (0.86f + 0.14f * smoothstep(0.35f, 0.7f, mare));
            c = mix(c, mix(c * 1.03f, mc, lit), disc);
            // Cloud wisps cross the moon.
            c = mix(c, t.cloud * 0.8f, band * disc * 0.35f);
        }
        return c;
    }

    // The ground's top edge at X.
    float ground(float X) const {
        const float far = hz - 0.02f - 0.05f * fbm(X * 2.4f, 4.1f, 4, t.seed + 5);
        (void)far;
        float g = hz + 0.01f * (fbm(X * 7, 1.3f, 3, t.seed) - 0.5f);
        if (scene == Scene::Azkaban) {
            // A crag under the dog.
            const float dx = (X - at.x) / scale;
            const float flat = std::max(std::abs(dx + 0.02f) - 0.45f, 0.0f);
            const float crag = 0.555f + 0.12f * std::pow(flat, 1.6f) + 0.03f * (fbm(X * 22, 7.0f, 4, t.seed + 9) - 0.5f) * std::min(1.0f, 0.3f + flat);
            g = std::min(g, crag);
        }
        return g;
    }

    C3 paint(float X, float v, float pix) const {
        C3 c;
        if (scene == Scene::Chamber) {
            c = Chamber{t, aspect, hz, {at.x - 0.10f, 0.42f}}.paint(X, v, pix);
        } else {
            c = sky(X, v, pix);
            // Far hills, hazy, and mist over them.
            const float far = hz - 0.03f - 0.06f * fbm(X * 2.4f, 4.1f, 4, t.seed + 5);
            c = mix(c, mix(t.far, t.horizon, 0.25f), coverage(far - v, pix) * 0.95f);
            const float mist_n = fbm(X * 3 + 9, v * 10, 4, t.seed + 100);
            c = mix(c, t.mist, clamp01(smoothstep(0.4f, 0.8f, mist_n) * std::exp(-std::abs(v - hz + 0.02f) / 0.05f) * 0.55f));
            // Near ground, lit along its top edge.
            const float g = ground(X);
            C3 land = t.land * (1.0f + 0.6f * fbm(X * 40, v * 40, 3, t.seed + 70));
            land = land + t.glow * (0.10f * std::exp(-std::max(v - g, 0.0f) / 0.006f));
            c = mix(c, land, coverage(g - v, pix));
        }

        // The subject.
        const V2 q = (V2{X, v} - at) * (1 / scale);
        const float qpix = pix / scale;
        Px px;
        px.c = c;
        px.a = 1;
        if (scene == Scene::Stone) paint_gem(px, q, qpix);
        if (scene == Scene::Chamber && q.x > -0.8f && q.x < 0.8f && q.y > -0.85f && q.y < 0.75f) paint_serpent(px, serpent, q, qpix, t, t.seed);
        c = px.c;
        if (scene == Scene::Azkaban && q.x > -0.9f && q.x < 0.8f && q.y > -0.7f && q.y < 0.6f) {
            const V2 moon{t.moon_pos.x * aspect, t.moon_pos.y};
            const float d = dog_shape(q, t.seed);
            const float cov = coverage(d, qpix);
            if (cov > 0) {
                // Near black, with a cold rim where the moon is behind.
                const float e = 0.004f;
                const V2 grad{dog_shape(q + V2{e, 0}, t.seed) - d, dog_shape(q + V2{0, e}, t.seed) - d};
                const float gl = std::max(len(grad), 1e-6f);
                const V2 n{grad.x / gl, grad.y / gl};
                const V2 to_moon = (moon - V2{X, v}) * (1 / std::max(len(moon - V2{X, v}), 1e-4f));
                const float rim = smoothstep(-0.035f, 0.0f, d) * clamp01(dot(n, to_moon));
                c = mix(c, hex(0x040509) + t.moon * (0.32f * rim), cov);
            }
            // Eyes: a faint pale glint.
            c = c + hex(0xD8E4FF) * (0.85f * coverage(sd_circle(q, {-0.545f, -0.325f}, 0.013f), qpix));
        }

        // Low mist in front.
        const float near_mist = smoothstep(0.45f, 0.85f, fbm(X * 2 + 4, v * 6, 4, t.seed + 130)) * smoothstep(hz - 0.02f, hz + 0.1f, v);
        c = mix(c, t.mist * 0.55f, clamp01(near_mist * 0.35f));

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
    const float span = scene == Scene::Stone ? 0.42f : 0.58f;
    const float cx = scene == Scene::Stone ? painter.at.x : painter.at.x - 0.04f;
    const float cy = scene == Scene::Stone ? painter.at.y : 0.36f;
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
