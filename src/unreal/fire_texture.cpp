#include "unreal/fire_texture.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <utility>

namespace lapifors::unreal {

namespace {

// Fire.dll's tables, built at start-up from appSin: a sine wave from 0 to
// 255, the same lifted by 32 (clamped), and the sine as a signed byte.
struct Tables {
    std::array<std::uint8_t, 256> sine{}, bright{}, signed_sine{};
    Tables() {
        for (int i = 0; i < 256; ++i) {
            const double v = std::sin(i * 0.00390625 * 6.2831854820251465) * 127.5 + 127.44999694824219;
            sine[i] = static_cast<std::uint8_t>(static_cast<int>(std::nearbyint(v)));  // appRound
            bright[i] = static_cast<std::uint8_t>(std::clamp(sine[i] + 32, 0, 255));
            signed_sine[i] = static_cast<std::uint8_t>(sine[i] + 128);
        }
    }
};
const Tables& tables() {
    static const Tables t;
    return t;
}

// Fire.dll's random numbers: a lagged xor over 64 words, shared by every
// fire texture. The original fills the words from appRand at start-up; the
// starting words here are our own, so the sparks differ in detail only.
struct Random {
    std::array<std::uint32_t, 64> words{};
    unsigned index = 0;  // in bytes, as the original keeps it
    Random() {
        std::mt19937 gen(0x46495245u);
        for (auto& w : words) w = gen();
    }
    std::uint32_t next() {
        const std::uint32_t v = words[((index + 0x80) & 0xfc) / 4];
        index = (index + 4) & 0xfc;
        words[index / 4] ^= v;
        return v;
    }
};
Random& random_state() {
    static Random r;
    return r;
}
std::uint32_t rand32() { return random_state().next(); }
std::uint8_t rand8() { return static_cast<std::uint8_t>(rand32()); }

constexpr std::uint8_t kSparkStars = 22;

}  // namespace

FireTexture::FireTexture(const TextureInfo& tex, std::vector<std::uint8_t> palette)
    : tex_(tex), palette_(std::move(palette)) {
    const FireSettings& f = *tex.fire;
    width_ = tex.width;
    height_ = tex.height;
    ubits_ = f.ubits;
    if (ubits_ == 0)
        while ((1 << ubits_) < width_) ++ubits_;
    umask_ = width_ - 1;
    vmask_ = height_ - 1;
    rising_ = f.rising;
    fx_frequency_ = f.fx_frequency;
    star_status_ = f.star_status;
    prime_count_ = f.prime_count;
    prime_current_ = f.prime_current;
    min_frame_rate_ = f.min_frame_rate;
    max_frame_rate_ = f.max_frame_rate;
    heat_.assign(static_cast<std::size_t>(std::max(width_, 0) * std::max(height_, 0)), 0);
    // PostLoad: the render table follows RenderHeat (each new cell is the
    // average of four, plus one, less what RenderHeat takes away).
    if (f.render_heat != f.old_render_heat) {
        for (int i = 0; i < 1024; ++i) {
            double v = i * 0.25 + 1.0 - (255 - f.render_heat) * 0.0625;
            v = std::clamp(v, 0.0, 255.0);
            table_[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(static_cast<int>(v));  // appFloor-free ftol: truncates
        }
    }
    // SparksLimit is kept between 4 and 0x2000; the array holds that many slots.
    sparks_limit_ = std::clamp(f.sparks_limit, 4, 0x2000);
    sparks_ = std::vector<Spark>(f.sparks.begin(), f.sparks.end());
    num_sparks_ = std::min<int>(f.num_sparks, static_cast<int>(sparks_.size()));
    if (num_sparks_ <= 0) num_sparks_ = static_cast<int>(sparks_.size());
    num_sparks_ = std::min(num_sparks_, sparks_limit_);
    sparks_.resize(static_cast<std::size_t>(std::max<int>(sparks_limit_, static_cast<int>(sparks_.size()))));
}

void FireTexture::tick(float dt) {
    // UTexture::Tick calls Prime first: ticks until PrimeCount is reached.
    while (prime_current_ < prime_count_) {
        ++prime_current_;
        constant_time_tick();
    }
    if (max_frame_rate_ == 0) {
        constant_time_tick();
        return;
    }
    const float min_time = 1.0f / std::clamp(max_frame_rate_, 0.1f, 100.0f);
    const float max_time = 1.0f / std::clamp(min_frame_rate_, 0.1f, 100.0f);
    accumulator_ += dt;
    if (accumulator_ < min_time) return;
    if (accumulator_ < max_time) {
        constant_time_tick();
        accumulator_ = 0;
        return;
    }
    constant_time_tick();
    accumulator_ -= max_time;
    if (accumulator_ > max_time) accumulator_ = max_time;
}

void FireTexture::constant_time_tick() {
    if (width_ < 8 || height_ < 8) return;
    redraw_sparks();
    if (rising_)
        spread_rising();
    else
        spread_slow();
    post_draw_sparks();
    ++serial_;
}

const std::vector<std::uint8_t>& FireTexture::rgba() {
    if (rgba_serial_ != serial_) {
        tex_.mips.resize(1);
        tex_.mips[0].width = width_;
        tex_.mips[0].height = height_;
        tex_.mips[0].data = heat_;
        tex_.format = TextureFormat::P8;
        std::string error;
        if (auto img = decode_rgba(tex_, 0, &palette_, error)) rgba_ = std::move(*img);
        rgba_serial_ = serial_;
    }
    return rgba_;
}

// Each cell becomes RenderTable[sum] of the three cells below it and the one
// below those, so heat climbs the texture; rows wrap at the edges. The field
// is updated in place, top row first, as the original does.
void FireTexture::spread_rising() {
    const int u = width_, v = height_;
    auto cell = [&](int x, int y) -> std::uint8_t& {
        return heat_[static_cast<std::size_t>(((y + v) % v) * u + ((x + u) % u))];
    };
    for (int y = 0; y < v; ++y)
        for (int x = 0; x < u; ++x) {
            const int sum = cell(x - 1, y + 1) + cell(x, y + 1) + cell(x + 1, y + 1) + cell(x, y + 2);
            cell(x, y) = table_[static_cast<std::size_t>(sum)];
        }
}

// Each cell becomes RenderTable[sum] of itself, its left and right
// neighbours and the cell below, in place (the left one is already new);
// the bottom row reads the top row as it was before this frame.
void FireTexture::spread_slow() {
    const int u = width_, v = height_;
    const std::vector<std::uint8_t> top(heat_.begin(), heat_.begin() + u);
    auto cell = [&](int x, int y) -> std::uint8_t& {
        return heat_[static_cast<std::size_t>(y * u + ((x + u) % u))];
    };
    for (int y = 0; y < v; ++y)
        for (int x = 0; x < u; ++x) {
            const int below = y + 1 < v ? cell(x, y + 1) : top[static_cast<std::size_t>(x)];
            const int sum = cell(x - 1, y) + cell(x + 1, y) + cell(x, y) + below;
            cell(x, y) = table_[static_cast<std::size_t>(sum)];
        }
}

FireTexture::Spark* FireTexture::new_spark() {
    if (num_sparks_ >= sparks_limit_) return nullptr;
    return &sparks_[static_cast<std::size_t>(num_sparks_++)];
}

void FireTexture::kill(Spark& s) {
    --num_sparks_;
    s = sparks_[static_cast<std::size_t>(num_sparks_)];
}

void FireTexture::move_xy(Spark& s, std::int8_t xs, std::int8_t ys) {
    // Each axis steps one cell with a chance of |speed| in 128.
    if (xs < 0) {
        if (static_cast<int>(rand32() & 0x7f) < -xs) s[2] = static_cast<std::uint8_t>((s[2] - 1) & umask_);
    } else if (static_cast<int>(rand32() & 0x7f) < xs) {
        s[2] = static_cast<std::uint8_t>((s[2] + 1) & umask_);
    }
    if (ys < 0) {
        if (static_cast<int>(rand32() & 0x7f) < -ys) s[3] = static_cast<std::uint8_t>((s[3] - 1) & vmask_);
    } else if (static_cast<int>(rand32() & 0x7f) < ys) {
        s[3] = static_cast<std::uint8_t>((s[3] + 1) & vmask_);
    }
}

void FireTexture::move(Spark& s) { move_xy(s, static_cast<std::int8_t>(s[4]), static_cast<std::int8_t>(s[5])); }

void FireTexture::move_two(Spark& s) {
    const auto xs = static_cast<std::int8_t>(s[4]);
    if (xs < 0) {
        if (static_cast<int>(rand32() & 0x7f) < -xs) s[2] = static_cast<std::uint8_t>((s[2] - 1) & umask_);
    } else if (static_cast<int>(rand32() & 0x7f) < xs) {
        s[2] = static_cast<std::uint8_t>((s[2] + 1) & umask_);
    }
    s[3] = static_cast<std::uint8_t>((s[3] - 2) & vmask_);
}

void FireTexture::move_angle(Spark& s, std::uint8_t angle) {
    const auto& t = tables();
    const auto xs = static_cast<std::int8_t>(static_cast<std::uint8_t>(t.sine[angle] - 0x7f));
    const auto ys = static_cast<std::int8_t>(static_cast<std::uint8_t>(t.sine[static_cast<std::uint8_t>(angle + 0x40)] - 0x7f));
    move_xy(s, xs, ys);
}

// A jagged line of heat from (x, y) by (dx, dy), each stored as a size with
// its sign in the low bit, fading from h1 to h2 (the lightning sparks).
void FireTexture::line(std::uint8_t x, std::uint8_t y, std::uint8_t dx, std::uint8_t dy, std::uint8_t h1, std::uint8_t h2) {
    if (((dy & 1) || (dx & 1)) && 2 * dy >= dx) {
        // Drawn from the far end instead.
        x = static_cast<std::uint8_t>(x + ((dx & 1) ? -static_cast<int>(dx) : dx));
        y = static_cast<std::uint8_t>(y + ((dy & 1) ? -static_cast<int>(dy) : dy));
        dx ^= 1;
        dy ^= 1;
        std::swap(h1, h2);
    }
    const int n = std::max(dx, dy) | 1;
    std::array<std::uint8_t, 256> jitter{};
    int total = 0;
    for (int i = 0; i < n; ++i) {
        jitter[static_cast<std::size_t>(i)] = rand8();
        total += jitter[static_cast<std::size_t>(i)];
    }
    const int sy = (dy & 1) ? -1 : 1, sdy = (dy & 1) ? -static_cast<int>(dy) : dy;
    const int sx = (dx & 1) ? -1 : 1, sdx = (dx & 1) ? -static_cast<int>(dx) : dx;
    const int heat_step = ((h2 - h1) * (1 << 23)) / n;
    int heat = h1 * (1 << 23);
    if (dx >= dy) {
        const int step = ((sdy * 64) - total) / n;
        int pos = y * 64;
        for (int i = 0; i < dx; ++i) {
            pos += jitter[static_cast<std::size_t>(i)] + step;
            const int row = (pos >> 6) & vmask_;
            const int col = x & umask_;
            x = static_cast<std::uint8_t>(x + sx);
            heat += heat_step;
            heat_[static_cast<std::size_t>((row << ubits_) + col)] = static_cast<std::uint8_t>(heat >> 23);
        }
    } else {
        const int step = ((sdx * 64) - total) / n;
        int pos = x * 64;
        for (int i = 0; i < dy; ++i) {
            pos += jitter[static_cast<std::size_t>(i)] + step;
            const int row = y & vmask_;
            const int col = (pos >> 6) & umask_;
            y = static_cast<std::uint8_t>(y + sy);
            heat += heat_step;
            heat_[static_cast<std::size_t>((row << ubits_) + col)] = static_cast<std::uint8_t>(heat >> 23);
        }
    }
}

void FireTexture::redraw_sparks() {
    const auto& t = tables();
    ++global_phase_;
    aux_phase_ = static_cast<std::uint8_t>(aux_phase_ + fx_frequency_);
    auto u8 = [](int v) { return static_cast<std::uint8_t>(v); };
    auto scaled = [](std::uint8_t a, std::uint8_t b) { return (static_cast<int>(a) * b) >> 8; };
    // Children start at random spots within 32 cells of their parent.
    auto near_x = [&](const Spark& s) { return u8(((rand8() & 0x1f) + s[2]) & umask_); };
    auto near_y = [&](const Spark& s) { return u8(((rand8() & 0x1f) + s[3]) & vmask_); };
    // Wander: one time in 16, a step of up to 7 cells each way.
    auto wander = [&](Spark& s) {
        if ((rand8() & 0xf) == 0xf) s[2] = u8(((rand8() & 0xf) + s[2] - 7) & umask_);
        if ((rand8() & 0xf) == 0xf) s[3] = u8(((rand8() & 0xf) + s[3] - 7) & vmask_);
    };
    for (int i = 0; i < num_sparks_; ++i) {
        Spark& s = sparks_[static_cast<std::size_t>(i)];
        std::uint8_t& heat = s[1];
        std::uint8_t& sx = s[2];
        std::uint8_t& sy = s[3];
        std::uint8_t& a = s[4];
        std::uint8_t& b = s[5];
        std::uint8_t& c = s[6];
        std::uint8_t& d = s[7];
        switch (s[0]) {
            case 0:  // Burn
                at(sx, sy) = rand8();
                break;
            case 1: {  // Sparkle
                const int x = scaled(rand8(), a) + sx;
                const int y = scaled(rand8(), b) + sy;
                at(x, y) = heat;
                break;
            }
            case 2:  // Pulse
                at(sx, sy) = heat;
                heat = u8(heat + d);
                break;
            case 3:  // Signal
                if (heat > c) at(sx, sy) = heat;
                heat = u8(heat + d);
                if (heat < d) heat = rand8();
                break;
            case 4:  // Blaze
                if (num_sparks_ < sparks_limit_ && rand8() < 0x80) {
                    Spark& n = *new_spark();
                    n[0] = 0x20, n[1] = heat, n[2] = sx, n[3] = sy;
                    n[4] = rand8();
                    n[5] = rand8();
                    n[6] = c, n[7] = d;
                }
                break;
            case 5:  // OzHasSpoken
                if (num_sparks_ < sparks_limit_ && rand8() < 0x80) {
                    Spark& n = *new_spark();
                    n[0] = 0x21, n[1] = heat, n[2] = sx, n[3] = sy;
                    n[4] = u8((rand8() & 0x7f) - 0x3f);
                    n[5] = 0x81, n[7] = 2;
                }
                break;
            case 6:  // Cone
                if (num_sparks_ < sparks_limit_ && rand8() < 0x40) {
                    Spark& n = *new_spark();
                    n[0] = 0x22, n[1] = heat, n[2] = sx, n[3] = sy;
                    n[4] = u8((rand8() & 0x7f) - 0x3f);
                    n[5] = 0, n[6] = 0x32;
                }
                break;
            case 7:  // BlazeRight
            case 8:  // BlazeLeft
                if (num_sparks_ < sparks_limit_ && rand8() < 0x40) {
                    Spark& n = *new_spark();
                    n[0] = 0x22, n[1] = heat, n[2] = sx, n[3] = sy;
                    n[4] = u8((rand8() & 0x3f) + (s[0] == 7 ? 0x3f : 0x80));
                    n[5] = 0xe3, n[6] = c;
                }
                break;
            case 9:  // Cylinder
            case 10: {  // Cylinder3D: only its near half
                const std::uint8_t phase = u8(a + 0x40);
                if (s[0] == 9 || phase < 0x80) {
                    const int v = std::min(t.sine[phase] + heat, 0xff);
                    at(u8(scaled(t.sine[a], b) + sx), sy) = u8(v);
                }
                a = u8(a + d);
                break;
            }
            case 11:  // Lissajous
                at(u8(scaled(t.sine[a], heat) + sx), u8(scaled(t.sine[b], heat) + sy)) = t.bright[u8(a + 0x40)];
                a = u8(a + c);
                b = u8(b + d);
                break;
            case 12: {  // Jugglers
                const int v = std::min(t.sine[u8(a + 0x40)] + heat, 0xff);
                at(sx, u8(scaled(t.sine[a], b) + sy)) = u8(v);
                a = u8(a + d);
                break;
            }
            case 13:  // Emit
            case 14:  // Fountain
                if (num_sparks_ < sparks_limit_ && rand8() < 0x40) {
                    Spark& n = *new_spark();
                    n[0] = s[0] == 13 ? 0x21 : 0x2a;
                    n[1] = heat, n[2] = sx, n[3] = sy, n[4] = a, n[5] = b, n[7] = d;
                }
                break;
            case 15:  // Flocks
                if (num_sparks_ < sparks_limit_) {
                    Spark& n = *new_spark();
                    n[0] = 0x27;
                    n[2] = near_x(s);
                    n[3] = near_y(s);
                    n[5] = a, n[4] = 0, n[6] = b, n[7] = d, n[1] = heat;
                    a = u8(a + c);
                }
                {
                    const std::uint8_t r1 = rand8() & 7, r2 = rand8() & 7;
                    sx = u8((r1 - r2 + sx) & umask_);
                    const std::uint8_t r3 = rand8() & 7, r4 = rand8() & 7;
                    sy = u8((r3 - r4 + sy) & vmask_);
                }
                break;
            case 16:  // Eels
                if (rand8() < 0x14 && num_sparks_ < sparks_limit_) {
                    Spark& n = *new_spark();
                    n[1] = heat, n[0] = 0x26;
                    n[2] = near_x(s);
                    n[3] = near_y(s);
                    n[4] = rand8();
                    n[5] = rand8();
                    n[6] = c;
                }
                wander(s);
                break;
            case 17:  // Organic
                if (num_sparks_ < sparks_limit_ && rand8() < 0x80) {
                    Spark& n = *new_spark();
                    n[0] = 0x23;
                    n[2] = u8((scaled(rand8(), c) + sx) & umask_);
                    n[3] = u8((scaled(rand8(), c) + sy) & vmask_);
                    n[4] = u8(rand8() - 0x7f);
                    n[5] = 0x81, n[6] = 0xff;
                }
                break;
            case 18:  // WanderOrganic
            case 19:  // RandomCloud
                if (num_sparks_ < sparks_limit_) {
                    Spark& n = *new_spark();
                    n[0] = s[0] == 18 ? 0x23 : 0x24;
                    n[2] = near_x(s);
                    n[3] = near_y(s);
                    n[4] = s[0] == 18 ? u8(rand8() - 0x7f) : u8((rand8() & 0x1f) - 0xf);
                    n[5] = 0x81, n[6] = s[0] == 18 ? 0xff : 0;
                }
                wander(s);
                break;
            case 20:  // CustomCloud
                if (num_sparks_ < sparks_limit_) {
                    Spark& n = *new_spark();
                    n[0] = 0x25;
                    n[2] = near_x(s);
                    n[3] = near_y(s);
                    n[4] = a, n[5] = b, n[6] = d;
                }
                {
                    const std::uint8_t r1 = rand8() & 7, r2 = rand8() & 7;
                    sx = u8((r1 - r2 + sx) & umask_);
                    const std::uint8_t r3 = rand8() & 7, r4 = rand8() & 7;
                    sy = u8((r3 - r4 + sy) & vmask_);
                }
                break;
            case 21:  // LocalCloud
                if (num_sparks_ < sparks_limit_) {
                    Spark& n = *new_spark();
                    n[0] = 0x25;
                    n[2] = u8((scaled(rand8(), c) + sx) & umask_);
                    n[3] = u8((scaled(rand8(), c) + sy) & vmask_);
                    n[4] = a, n[5] = b, n[6] = d;
                }
                break;
            case kSparkStars:
                at(sx, sy) = b;
                break;
            case 23:  // LineLightning
            case 24:  // RampLightning
                if (heat == 0) break;
                if (c > 0) {
                    --c;
                    line(sx, sy, a, b, heat, s[0] == 23 ? heat : u8(heat >> 3));
                } else if (rand8() >= d) {
                    c = u8((rand8() + 1) & 5);
                }
                break;
            case 25:  // SphereLightning
                if (rand8() >= d) {
                    const std::uint8_t r = rand8();
                    const int half = c / 2;
                    int ex = (t.sine[r] * c >> 8) - half;
                    int ey = (t.sine[u8(r + 0x40)] * c >> 8) - half;
                    ex = ex > 0 ? (ex & ~1) : ((-ex) | 1);
                    ey = ey > 0 ? (ey & ~1) : ((-ey) | 1);
                    line(sx, sy, u8(ex), u8(ey), heat, u8(heat >> 2));
                }
                break;
            case 26:  // Wheel
                if (num_sparks_ < sparks_limit_) {
                    Spark& n = *new_spark();
                    n[0] = 0x27, n[2] = sx, n[3] = sy, n[5] = a, n[4] = 0, n[6] = b, n[7] = d, n[1] = heat;
                }
                a = u8(a + c);
                break;
            case 27:  // Gametes
                if (rand8() < 0x14 && num_sparks_ < sparks_limit_) {
                    Spark& n = *new_spark();
                    n[0] = 0x2b, n[1] = heat;
                    n[2] = near_x(s);
                    n[3] = near_y(s);
                    n[4] = rand8();
                    n[6] = c;
                    n[7] = rand8();
                }
                wander(s);
                break;
            case 28:  // Sprinkler
                if (num_sparks_ < sparks_limit_) {
                    Spark& n = *new_spark();
                    n[0] = 0x28, n[2] = sx, n[3] = sy, n[1] = heat, n[4] = a, n[5] = b, n[6] = c, n[7] = 2;
                }
                a = u8(a + d);
                break;
            case 29:
                at(u8(scaled(t.sine[a], heat) + sx), sy) = t.bright[u8(a + 0x40)];
                a = u8(a + c);
                break;
            case 30:
                at(sx, u8(scaled(t.sine[b], heat) + sy)) = t.bright[u8(b + 0x40)];
                b = u8(b + d);
                break;
            // The sparks the ones above give off, each living a while.
            case 0x20:
                heat = u8(heat - 5);
                if (heat >= 0xfb) { kill(s); break; }
                at(sx, sy) = heat;
                move(s);
                break;
            case 0x21:
                heat = u8(heat - d);
                if (heat <= d) { kill(s); break; }
                at(sx, sy) = heat;
                move(s);
                break;
            case 0x22:
                if (--c == 0) { kill(s); break; }
                at(sx, sy) = heat;
                move(s);
                if (static_cast<std::int8_t>(b) < 0x7a) b = u8(b + 3);
                break;
            case 0x23:
                c = u8(c - 3);
                if (c <= 0xbe) { kill(s); break; }
                at(sx, sy) = c;
                move_two(s);
                break;
            case 0x24:
                c = u8(c + 4);
                if (c >= 0xfa) { kill(s); break; }
                at(sx, sy) = c;
                move_two(s);
                break;
            case 0x25:
                c = u8(c + 4);
                if (c >= 0xfa) { kill(s); break; }
                at(sx, sy) = c;
                move(s);
                break;
            case 0x26:
                if (--c == 0xff) { kill(s); break; }
                at(sx, sy) = heat;
                move(s);
                break;
            case 0x27: {
                if (--c == 0xff) { kill(s); break; }
                at(sx, sy) = heat;
                const std::uint8_t angle = b;
                // A and B together are a 16-bit angle turned by D/16 a frame.
                const std::uint16_t word = static_cast<std::uint16_t>((a | (b << 8)) + (d << 4));
                a = u8(word), b = u8(word >> 8);
                move_xy(s, static_cast<std::int8_t>(t.signed_sine[u8(angle + 0x40)]), static_cast<std::int8_t>(t.signed_sine[angle]));
                break;
            }
            case 0x28: {
                if (--c == 0xff) { kill(s); break; }
                at(sx, sy) = heat;
                const auto xs = static_cast<std::int8_t>(u8(t.sine[u8(a + 0x40)] + 0x80));
                a = u8(a + d);
                move_xy(s, xs, static_cast<std::int8_t>(b));
                break;
            }
            case 0x29:
                heat = u8(heat - c);
                if (heat >= 0xfa) { kill(s); break; }
                at(sx, sy) = heat;
                move(s);
                break;
            case 0x2a:
                heat = u8(heat - d);
                if (heat <= 0x32) { kill(s); break; }
                at(sx, sy) = heat;
                move(s);
                if ((global_phase_ & 1) && static_cast<std::int8_t>(b) < 0x7c) b = u8(b + 3);
                break;
            case 0x2b: {
                if (--c == 0xff) { kill(s); break; }
                at(sx, sy) = heat;
                a = u8(a + 7);
                std::uint8_t swing = a & 0x7f;
                if (swing > 0x3f) swing = u8(0x7f - swing);
                move_angle(s, u8(d + swing));
                break;
            }
            default:
                break;
        }
    }
}

// Stars twinkle: each Stars spark remembers the heat under it and, where that
// has cooled below 0x26, lights it again with its own.
void FireTexture::post_draw_sparks() {
    if (!star_status_) return;
    bool any = false;
    for (int i = 0; i < num_sparks_; ++i) {
        Spark& s = sparks_[static_cast<std::size_t>(i)];
        if (s[0] != kSparkStars) continue;
        std::uint8_t& cell = at(s[2], s[3]);
        any = true;
        s[5] = cell;
        if (cell < 0x26) cell = s[4];
    }
    if (!any) star_status_ = false;
}

}  // namespace lapifors::unreal
