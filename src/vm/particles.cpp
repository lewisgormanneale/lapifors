#include "vm/particles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <string>
#include <string_view>

#include "vm/names.h"
#include "vm/world.h"

namespace lapifors::vm {

namespace {
// Debug logs, switched on by environment variables (read once: some are
// asked many times a tick).
const bool kParticleLog = std::getenv("LAPIFORS_PARTICLE_LOG") != nullptr;

using V3 = std::array<float, 3>;
constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kRotToRad = kPi / 32768.0f;

V3 add(const V3& a, const V3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
V3 sub(const V3& a, const V3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
V3 scale(const V3& a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }
float dot(const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
V3 cross(const V3& a, const V3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
V3 normal(const V3& a) {
    const float l = std::sqrt(dot(a, a));
    return l > 1e-6f ? scale(a, 1.0f / l) : V3{0, 0, 0};
}

// Struct members by name: a struct Value keeps its members in the struct
// type's slot order.
const Value* member(const Property* p, const Value& v, std::string_view name, const Property** found = nullptr) {
    if (!p || !p->struct_type) return nullptr;
    const Property* m = p->struct_type->find_property(intern(name));
    if (!m || static_cast<std::size_t>(m->slot) >= v.elems.size()) return nullptr;
    if (found) *found = m;
    return &v.elems[static_cast<std::size_t>(m->slot)];
}
float member_f(const Property* p, const Value& v, std::string_view name, float otherwise = 0) {
    const Value* m = member(p, v, name);
    return m ? m->as_float() : otherwise;
}

// A ParticleEmitter's properties, read by name.
struct Reader {
    World& w;
    Object* o;
    const Value& v(std::string_view n) const { return w.prop(o, n); }
    float f(std::string_view n) const { return v(n).as_float(); }
    int i(std::string_view n) const { return v(n).as_int(); }
    bool b(std::string_view n) const { return v(n).as_bool(); }
    const Property* p(std::string_view n) const { return o && o->cls ? w.find_prop(o->cls, intern(n)) : nullptr; }
    // A Range (Min, Max).
    std::pair<float, float> range(std::string_view n) const {
        const Property* pr = p(n);
        const Value& x = v(n);
        return {member_f(pr, x, "Min"), member_f(pr, x, "Max")};
    }
    // A RangeVector (X, Y, Z ranges).
    std::array<std::pair<float, float>, 3> range_vector(std::string_view n) const {
        std::array<std::pair<float, float>, 3> out{};
        const Property* pr = p(n);
        const Value& x = v(n);
        const char* axes[3] = {"X", "Y", "Z"};
        for (std::size_t a = 0; a < 3; ++a) {
            const Property* mp = nullptr;
            if (const Value* m = member(pr, x, axes[a], &mp)) out[a] = {member_f(mp, *m, "Min"), member_f(mp, *m, "Max")};
        }
        return out;
    }
    V3 vec(std::string_view n) const {
        const Property* pr = p(n);
        const Value& x = v(n);
        return {member_f(pr, x, "X"), member_f(pr, x, "Y"), member_f(pr, x, "Z")};
    }
};

// A time-keyed scale (ColorScale, SizeScale): the value at `t` (0..1),
// interpolated between the keys around it.
template <class T, class Get>
T keyed(const Property* p, const Value& array, float t, T first, Get get) {
    const Property* inner = p ? p->inner.get() : nullptr;
    if (!inner || array.elems.empty()) return first;
    float prev_t = 0;
    T prev = get(inner, array.elems[0]);
    for (const Value& e : array.elems) {
        const float at = member_f(inner, e, "RelativeTime");
        const T here = get(inner, e);
        if (t <= at) {
            if (at <= prev_t) return here;
            const float k = (t - prev_t) / (at - prev_t);
            return prev + (here - prev) * k;
        }
        prev_t = at;
        prev = here;
    }
    return prev;
}

struct Colour4 {
    float c[4] = {1, 1, 1, 1};
    Colour4 operator+(const Colour4& o) const { return {{c[0] + o.c[0], c[1] + o.c[1], c[2] + o.c[2], c[3] + o.c[3]}}; }
    Colour4 operator-(const Colour4& o) const { return {{c[0] - o.c[0], c[1] - o.c[1], c[2] - o.c[2], c[3] - o.c[3]}}; }
    Colour4 operator*(float k) const { return {{c[0] * k, c[1] * k, c[2] * k, c[3] * k}}; }
};

Colour4 colour_of(const Property* p, const Value& v) {
    // Unreal's Color: bytes B, G, R, A, members found by name.
    return {{member_f(p, v, "R", 255) / 255.0f, member_f(p, v, "G", 255) / 255.0f, member_f(p, v, "B", 255) / 255.0f,
             member_f(p, v, "A", 255) / 255.0f}};
}

}  // namespace

struct ParticleSystem::State {
    Object* emitter = nullptr;
    Object* actor = nullptr;
    struct Particle {
        bool alive = false;
        V3 location{}, velocity{}, start_size{};
        V3 start_location{};  // where it was spawned (UE2 Particle.StartLocation)
        V3 velocity_multiplier{1, 1, 1};  // UE2 Particle.VelocityMultiplier (VelocityScale)
        float time = 0, lifetime = 1;
        V3 start_spin{}, spin_rate{};
        V3 colour_multiplier{1, 1, 1};
        int subdivision = 0;
        // BeamEmitter: the end point picked at spawn (an offset from the
        // particle, or a place in the world), and which BeamEndPoints entry.
        V3 beam_offset{};
        int beam_end = -1;
    };
    std::vector<Particle> particles;
    bool initialized = false;
    bool inactive = false;      // spawns no more and every particle is gone
    float initial_delay = 0;
    float pps_fraction = 0;
    int next = 0;               // slot the next particle goes in
    int spawned = 0;            // since the last reset
    bool all_spawned_once = false;
    float reset_wait = -1;      // AutoReset: seconds until the reset
    float trigger_spawn_left = 0;  // SpawnOnTriggerPPS: particles still to come
    bool seen = false;          // still part of a live Emitter this tick
    bool killed = false;        // Emitter.Kill: never spawns again
    float log_wait = 0;         // LAPIFORS_PARTICLE_LOG
    float line_time = 0;        // KW line shape: seconds since the emitter began filling its line
};

ParticleSystem::ParticleSystem(World& world) : world_(world) {
    emitter_class_ = world_.rt.find_class("Engine", "Emitter");
}

ParticleSystem::~ParticleSystem() = default;

ParticleSystem::State& ParticleSystem::state(Object* emitter, Object* actor) {
    auto& s = states_[emitter];
    if (!s) {
        s = std::make_unique<State>();
        s->emitter = emitter;
        s->actor = actor;
    }
    return *s;
}

void ParticleSystem::reset(State& s) {
    Reader r{world_, s.emitter};
    const int max = std::clamp(r.i("MaxParticles"), 0, 4096);
    s.particles.assign(static_cast<std::size_t>(max), {});
    s.next = 0;
    s.spawned = 0;
    s.all_spawned_once = false;
    s.pps_fraction = 0;
    s.inactive = false;
    s.reset_wait = -1;
    const auto delay = r.range("InitialDelayRange");
    std::uniform_real_distribution<float> u(delay.first, std::max(delay.first, delay.second));
    s.initial_delay = u(random_);
}

// UE2's BeamEmitter picks one of BeamEndPoints for each particle it spawns,
// by their Weight, and a random Offset within that entry's ranges (used by
// PTEP_Offset, PTEP_Actor, PTEP_TraceOffset and PTEP_OffsetAsAbsolute).
void ParticleSystem::pick_beam_end(State& s, std::size_t index, const void* reader) {
    const Reader& r = *static_cast<const Reader*>(reader);
    State::Particle& p = s.particles[index];
    const Property* ep = r.p("BeamEndPoints");
    const Value& ends = r.v("BeamEndPoints");
    const Property* inner = ep ? ep->inner.get() : nullptr;
    if (!inner || ends.elems.empty()) return;
    float total = 0;
    for (const Value& e : ends.elems) total += std::max(0.0f, member_f(inner, e, "Weight"));
    std::size_t pick = 0;
    if (total > 0) {
        float x = std::uniform_real_distribution<float>(0, total)(random_);
        for (std::size_t i = 0; i < ends.elems.size(); ++i) {
            x -= std::max(0.0f, member_f(inner, ends.elems[i], "Weight"));
            if (x <= 0) {
                pick = i;
                break;
            }
        }
    }
    p.beam_end = static_cast<int>(pick);
    const Property* op = nullptr;
    const Value* off = member(inner, ends.elems[pick], "Offset", &op);
    const char* axes[3] = {"X", "Y", "Z"};
    for (std::size_t a = 0; a < 3 && off; ++a) {
        const Property* ap = nullptr;
        if (const Value* m = member(op, *off, axes[a], &ap)) {
            const float lo = member_f(ap, *m, "Min"), hi = member_f(ap, *m, "Max");
            p.beam_offset[a] = hi > lo ? std::uniform_real_distribution<float>(lo, hi)(random_) : lo;
        }
    }
}

namespace {
// How many points a beam is drawn through: its high frequency points when
// it has high frequency noise, else its low frequency points when it has
// that, else just its two ends.
int beam_points(const Reader& r) {
    auto any = [&](std::string_view n) {
        for (const auto& [lo, hi] : r.range_vector(n))
            if (lo != 0 || hi != 0) return true;
        return false;
    };
    if (any("HighFrequencyNoiseRange")) return std::clamp(r.i("HighFrequencyPoints"), 2, 64);
    if (any("LowFrequencyNoiseRange")) return std::clamp(r.i("LowFrequencyPoints"), 2, 64);
    return 2;
}
}  // namespace

int ParticleSystem::beam_max_pieces(const void* reader) { return beam_points(*static_cast<const Reader*>(reader)) - 1; }

// One beam particle as pieces of a strip from where the particle is to its
// end point (EBeamEndPointType: velocity, distance, offset, actor, trace
// offset, absolute offset), bent by new low and high frequency noise each
// frame as UE2 does. `look` has the particle's place, size and colour.
void ParticleSystem::beam_pieces(State& s, std::size_t index, const ParticleSprite& look, const void* reader,
                                 std::vector<ParticleSprite>& out) {
    const Reader& r = *static_cast<const Reader*>(reader);
    const State::Particle& p = s.particles[index];
    const V3 start = look.location;
    V3 end = add(start, p.velocity);
    switch (r.i("DetermineEndPointBy")) {
        case 0: end = add(start, p.velocity); break;  // PTEP_Velocity
        case 1: {                                     // PTEP_Distance
            const auto [lo, hi] = r.range("BeamDistance");
            end = add(start, scale(normal(p.velocity), (lo + hi) * 0.5f));
            break;
        }
        case 2: end = add(start, p.beam_offset); break;  // PTEP_Offset
        case 3: {                                        // PTEP_Actor
            end = add(start, p.beam_offset);
            const Property* ep = r.p("BeamEndPoints");
            const Value& ends = r.v("BeamEndPoints");
            if (ep && ep->inner && p.beam_end >= 0 && static_cast<std::size_t>(p.beam_end) < ends.elems.size()) {
                const Value* tag = member(ep->inner.get(), ends.elems[static_cast<std::size_t>(p.beam_end)], "ActorTag");
                if (tag && tag->i != 0)
                    for (Object* a : world_.actors)
                        if (world_.prop(a, "Tag").i == tag->i && !world_.prop(a, "bDeleteMe").as_bool()) {
                            const Value& l = world_.prop(a, "Location");
                            if (l.elems.size() >= 3)
                                end = add({l.elems[0].as_float(), l.elems[1].as_float(), l.elems[2].as_float()}, p.beam_offset);
                            break;
                        }
            }
            break;
        }
        case 4: {  // PTEP_TraceOffset
            end = add(start, p.beam_offset);
            if (auto hit = world_.trace(start, end)) end = hit->location;
            break;
        }
        case 5: end = p.beam_offset; break;  // PTEP_OffsetAsAbsolute
        default: break;
    }
    const int count = beam_points(r);
    std::vector<V3> points(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(count - 1);
        points[static_cast<std::size_t>(i)] = add(start, scale(sub(end, start), t));
    }
    auto noise = [&](const std::array<std::pair<float, float>, 3>& range) {
        V3 n{};
        for (std::size_t a = 0; a < 3; ++a)  // FRange::GetRand, as in spawn_particles
            n[a] = range[a].first + (range[a].second - range[a].first) * std::uniform_real_distribution<float>(0, 1)(random_);
        return n;
    };
    if (count > 2) {
        // Low frequency bends (a few points, the strip between them
        // straight), then high frequency jitter on every point; the ends stay.
        const auto low = r.range_vector("LowFrequencyNoiseRange");
        const auto high = r.range_vector("HighFrequencyNoiseRange");
        const int lf = std::clamp(r.i("LowFrequencyPoints"), 2, count);
        std::vector<V3> bends(static_cast<std::size_t>(lf));
        for (int k = 1; k + 1 < lf; ++k) bends[static_cast<std::size_t>(k)] = noise(low);
        for (int i = 1; i + 1 < count; ++i) {
            const float at = static_cast<float>(i) / static_cast<float>(count - 1) * static_cast<float>(lf - 1);
            const int k = std::min(lf - 2, static_cast<int>(at));
            const float f = at - static_cast<float>(k);
            const V3 bend = add(scale(bends[static_cast<std::size_t>(k)], 1 - f), scale(bends[static_cast<std::size_t>(k + 1)], f));
            points[static_cast<std::size_t>(i)] = add(add(points[static_cast<std::size_t>(i)], bend), noise(high));
        }
    }
    const float u_scale = r.f("BeamTextureUScale") > 0 ? r.f("BeamTextureUScale") : 1.0f;
    for (int i = 0; i + 1 < count; ++i) {
        const V3 a = points[static_cast<std::size_t>(i)], b = points[static_cast<std::size_t>(i + 1)];
        ParticleSprite piece = look;
        piece.location = scale(add(a, b), 0.5f);
        piece.velocity = sub(b, a);
        piece.size = {look.size[0], std::sqrt(dot(piece.velocity, piece.velocity)) * 0.5f, 0};
        piece.spin = 0;
        piece.u0 = static_cast<float>(i) / static_cast<float>(count - 1) * u_scale;
        piece.u1 = static_cast<float>(i + 1) / static_cast<float>(count - 1) * u_scale;
        out.push_back(piece);
    }
}

// KW PTLS_Line: the Emitter actor's LineExpression delegate gives a point
// along a line for alpha in 0..1 as coords (Origin, and axes the script
// fills with its own scatter), in the emitter's space. With bAddOverTime the
// line grows from alpha 0 to 1 over fTimeToFill seconds. Inferred from
// Engine.Emitter's comments and RetractumSpell.LineForFX (the native code
// isn't available): a particle starts at Origin + XAxis + YAxis + ZAxis for a
// random alpha within the filled part.
ParticleSystem::V3 ParticleSystem::line_point(State& s) {
    Object* actor = s.actor;
    if (!actor) return {};
    const Value& d = world_.prop(actor, "__LineExpression__Delegate");
    if (d.type != ValueType::Delegate || d.i == 0) return {};
    Object* target = d.o ? d.o : actor;
    Function* fn = world_.rt.find_function(target, d.i);
    if (!fn) return {};
    float fill = 1;
    if (world_.prop(actor, "bAddOverTime").as_bool()) {
        const float time_to_fill = world_.prop(actor, "fTimeToFill").as_float();
        fill = time_to_fill > 0 ? std::clamp(s.line_time / time_to_fill, 0.0f, 1.0f) : 1.0f;
    }
    const float alpha = std::uniform_real_distribution<float>(0, std::max(fill, 1e-3f))(random_);
    const Value c = world_.rt.call(target, fn, {Value::flt(alpha)});
    V3 out{};
    for (std::size_t m = 0; m < 4 && m < c.elems.size(); ++m)
        for (std::size_t k = 0; k < 3 && k < c.elems[m].elems.size(); ++k) out[k] += c.elems[m].elems[k].as_float();
    return out;
}

void ParticleSystem::spawn_particles(State& s, int count, float spread_dt) {
    if (s.particles.empty() || count <= 0) return;
    Reader r{world_, s.emitter};
    Object* owner = s.actor;
    // UE2's FRange::GetRand: Min + (Max - Min) * appFrand(), so a range
    // written backwards (Min > Max) still spreads over both ends.
    auto uni = [&](std::pair<float, float> range) {
        if (range.second == range.first) return range.first;
        return range.first + (range.second - range.first) * std::uniform_real_distribution<float>(0, 1)(random_);
    };
    const bool respawn = r.b("RespawnDeadParticles");
    const int coords = r.i("CoordinateSystem");  // 0 independent, 1 relative, 2 absolute
    const Value& loc = world_.prop(owner, "Location");
    const Value& rot = world_.prop(owner, "Rotation");
    V3 owner_location{}, owner_rotation{};
    for (std::size_t k = 0; k < 3; ++k) {
        if (k < loc.elems.size()) owner_location[k] = loc.elems[k].as_float();
        if (k < rot.elems.size()) owner_rotation[k] = static_cast<float>(rot.elems[k].as_int()) * kRotToRad;
    }
    const render::Mat4 turn = render::unreal_transform({0, 0, 0}, owner_rotation, {1, 1, 1});
    const V3 offset = r.vec("StartLocationOffset");
    const auto box = r.range_vector("StartLocationRange");
    const auto sphere = r.range("SphereRadiusRange");
    const auto polar = r.range_vector("StartLocationPolarRange");
    const int shape = r.i("StartLocationShape");
    const auto velocity_range = r.range_vector("StartVelocityRange");
    const auto radial = r.range("StartVelocityRadialRange");
    const int direction_from = r.i("GetVelocityDirectionFrom");
    const auto size_range = r.range_vector("StartSizeRange");
    const bool uniform_size = r.b("UniformSize");
    const auto lifetime = r.range("LifetimeRange");
    const auto initial_time = r.range("InitialTimeRange");
    const auto spin_start = r.range_vector("StartSpinRange");
    const auto spin_rate = r.range_vector("SpinsPerSecondRange");
    const auto spin_dir = r.range_vector("SpinCCWorCW");
    const bool spin = r.b("SpinParticles");
    const auto multiplier = r.range_vector("ColorMultiplierRange");
    const int subdivisions = std::max(1, r.i("TextureUSubdivisions")) * std::max(1, r.i("TextureVSubdivisions"));
    const bool random_subdivision = r.b("UseRandomSubdivision");
    const int sub_start = r.i("SubdivisionStart");
    const int sub_end = r.i("SubdivisionEnd") > 0 ? r.i("SubdivisionEnd") : subdivisions;
    static Class* beam_class = world_.rt.find_class("Engine", "BeamEmitter");
    const bool beam = beam_class && s.emitter->is_a(beam_class);
    const auto max = static_cast<int>(s.particles.size());
    for (int n = 0; n < count; ++n) {
        if (!respawn && s.spawned >= max) break;
        auto& p = s.particles[static_cast<std::size_t>(s.next)];
        s.next = (s.next + 1) % max;
        ++s.spawned;
        if (s.spawned >= max) s.all_spawned_once = true;
        p = {};
        p.alive = true;
        // Where it starts, in the owner's space.
        V3 start = offset;
        // KW's EParticleStartLocationShape adds PTLS_Line (3) before PTLS_All (4).
        if (shape == 0 || shape == 4)
            start = add(start, {uni(box[0]), uni(box[1]), uni(box[2])});
        if (shape == 3) start = add(start, line_point(s));
        if (shape == 1 || shape == 4) {
            V3 dir;
            do {
                std::uniform_real_distribution<float> u(-1, 1);
                dir = {u(random_), u(random_), u(random_)};
            } while (dot(dir, dir) > 1 || dot(dir, dir) < 1e-4f);
            start = add(start, scale(normal(dir), uni(sphere)));
        }
        if (shape == 2) {
            const float yaw = uni(polar[0]) * kRotToRad, pitch = uni(polar[1]) * kRotToRad, dist = uni(polar[2]);
            start = add(start, {dist * std::cos(pitch) * std::cos(yaw), dist * std::cos(pitch) * std::sin(yaw), dist * std::sin(pitch)});
        }
        V3 velocity{uni(velocity_range[0]), uni(velocity_range[1]), uni(velocity_range[2])};
        if (direction_from != 0) {
            V3 dir = normal(start);
            if (direction_from == 2) dir = scale(dir, -1);
            velocity = add(velocity, scale(dir, uni(radial)));
        }
        if (coords != 2) {
            start = render::transform_direction(turn, start);
            velocity = render::transform_direction(turn, velocity);
        }
        if (coords == 0) start = add(start, owner_location);
        p.location = start;
        p.start_location = start;
        p.velocity = velocity;
        p.start_size = {uni(size_range[0]), uni(size_range[1]), uni(size_range[2])};
        if (uniform_size) p.start_size[1] = p.start_size[2] = p.start_size[0];
        p.lifetime = std::max(0.01f, uni(lifetime));
        p.time = uni(initial_time) + (spread_dt > 0 ? std::uniform_real_distribution<float>(0, spread_dt)(random_) : 0.0f);
        if (spin)
            for (std::size_t k = 0; k < 3; ++k) {
                const float sign = std::uniform_real_distribution<float>(0, 1)(random_) < uni(spin_dir[k]) ? 1.0f : -1.0f;
                p.start_spin[k] = uni(spin_start[k]) * 2 * kPi;
                p.spin_rate[k] = sign * uni(spin_rate[k]) * 2 * kPi;
            }
        p.colour_multiplier = {uni(multiplier[0]), uni(multiplier[1]), uni(multiplier[2])};
        if (random_subdivision)
            p.subdivision = std::uniform_int_distribution<int>(sub_start, std::max(sub_start, sub_end - 1))(random_);
        if (beam) pick_beam_end(s, static_cast<std::size_t>(&p - s.particles.data()), &r);
    }
}

void ParticleSystem::update(State& s, float dt) {
    Reader r{world_, s.emitter};
    s.line_time += dt;
    if (!s.initialized) {
        s.initialized = true;
        reset(s);
        // Warm up: run the emitter for a while before it is first seen.
        const float warm = r.f("RelativeWarmupTime"), ticks = r.f("WarmupTicksPerSecond");
        if (warm > 0 && ticks > 0) {
            const float span = warm * std::max(0.01f, r.range("LifetimeRange").second);
            const int steps = std::min(600, static_cast<int>(std::ceil(span * ticks)));
            for (int k = 0; k < steps; ++k) update(s, 1.0f / ticks);
        }
    }
    if (s.particles.size() != static_cast<std::size_t>(std::clamp(r.i("MaxParticles"), 0, 4096))) reset(s);
    if (s.initial_delay > 0) {
        s.initial_delay -= dt;
        if (s.initial_delay > 0) return;
        dt = -s.initial_delay;
        s.initial_delay = 0;
    }
    // Move and age the particles.
    const V3 acceleration = r.vec("Acceleration");
    const auto loss = r.range_vector("VelocityLossRange");
    const V3 max_velocity = r.vec("MaxAbsVelocity");
    // UseVelocityScale: each particle's VelocityMultiplier follows the
    // VelocityScale keys over its life (VelocityScaleRepeats + 1 times),
    // starting from (1,1,1) at time 0; past the last key it stays as it
    // was. The particle moves by Velocity * VelocityMultiplier
    // (Engine.dll UParticleEmitter::UpdateParticles, 0x10467628).
    const bool use_velocity_scale = r.b("UseVelocityScale");
    const Property* scale_prop = use_velocity_scale ? r.p("VelocityScale") : nullptr;
    const Property* scale_inner = scale_prop ? scale_prop->inner.get() : nullptr;
    const Value& scale_keys = r.v("VelocityScale");
    const float scale_repeats = use_velocity_scale ? r.f("VelocityScaleRepeats") : 0.0f;
    const auto velocity_scale = [&](State::Particle& p) {
        const float life = std::min(p.time / p.lifetime, 1.0f);
        const float x = (scale_repeats + 1.0f) * life;
        const float t = x - std::floor(x);  // appFractional
        float prev_t = 0;
        V3 prev{1, 1, 1};
        for (const Value& e : scale_keys.elems) {
            const float at = member_f(scale_inner, e, "RelativeTime");
            const Property* vp = nullptr;
            const Value* rv = member(scale_inner, e, "RelativeVelocity", &vp);
            const V3 here = rv ? V3{member_f(vp, *rv, "X"), member_f(vp, *rv, "Y"), member_f(vp, *rv, "Z")} : V3{};
            if (at >= t) {
                const float k = at != 0 ? (t - prev_t) / (at - prev_t) : 1.0f;
                for (std::size_t c = 0; c < 3; ++c) p.velocity_multiplier[c] = prev[c] + (here[c] - prev[c]) * k;
                return;
            }
            prev_t = at;
            prev = here;
        }
    };
    // KW's ParticleEmitter.AttractingActor: while it is set, each particle is
    // placed on the line from where it was spawned to that actor's Location,
    // Time/MaxLifetime of the way along, instead of moving by its velocity
    // (Engine.dll UParticleEmitter::UpdateParticles, 0x10466816).
    Object* attractor = r.v("AttractingActor").o;
    if (attractor && world_.prop(attractor, "bDeleteMe").as_bool()) attractor = nullptr;
    V3 attract_to{};
    if (attractor) {
        const Value& at = world_.prop(attractor, "Location");
        for (std::size_t k = 0; k < 3 && k < at.elems.size(); ++k) attract_to[k] = at.elems[k].as_float();
    }
    int alive = 0;
    for (auto& p : s.particles) {
        if (!p.alive) continue;
        p.time += dt;
        if (p.time >= p.lifetime) {
            p.alive = false;
            continue;
        }
        ++alive;
        if (attractor) {
            const float t = p.lifetime > 0 ? p.time / p.lifetime : 0.0f;
            for (std::size_t k = 0; k < 3; ++k) p.location[k] = p.start_location[k] + (attract_to[k] - p.start_location[k]) * t;
            continue;
        }
        for (std::size_t k = 0; k < 3; ++k) {
            p.velocity[k] += acceleration[k] * dt;
            const float l = (loss[k].first + loss[k].second) * 0.5f;
            if (l > 0) p.velocity[k] -= p.velocity[k] * std::min(1.0f, l * dt);
            if (max_velocity[k] > 0) p.velocity[k] = std::clamp(p.velocity[k], -max_velocity[k], max_velocity[k]);
            p.location[k] += p.velocity[k] * p.velocity_multiplier[k] * dt;
        }
        if (use_velocity_scale && p.lifetime != 0) velocity_scale(p);
    }
    // Spawn.
    const bool disabled = r.b("Disabled") || s.killed;
    if (!disabled && !s.inactive) {
        const int max = static_cast<int>(s.particles.size());
        float pps = r.f("ParticlesPerSecond");
        const float initial = r.f("InitialParticlesPerSecond");
        const float steady = static_cast<float>(max) / std::max(0.01f, r.range("LifetimeRange").second);
        // The first MaxParticles come at InitialParticlesPerSecond, which
        // AutomaticInitialSpawning works out itself (MaxParticles over the
        // longest lifetime, filling the emitter) and ignores when it is set:
        // "InitialParticlesPerSecond will only be used if
        // AutomaticInitialSpawning is set to false" (KW's Emitter.SetActive).
        // The Retractum strand (200 particles living 0.15 s, Initial 50 with
        // Automatic on) was a few dots at 50 a second.
        const bool automatic = r.b("AutomaticInitialSpawning");
        if (!s.all_spawned_once && (automatic || initial > 0)) pps = automatic ? std::max(pps, steady) : initial;
        // With no ParticlesPerSecond, UE2 keeps the emitter full: dead ones
        // are respawned as they die (the spell cursor's sparkles go on
        // however long you aim).
        if (pps <= 0 && s.all_spawned_once && r.b("RespawnDeadParticles")) pps = steady;
        if (s.trigger_spawn_left > 0) {
            const float extra = std::min(s.trigger_spawn_left, r.f("SpawnOnTriggerPPS") * dt);
            s.trigger_spawn_left -= extra;
            s.pps_fraction += extra;
        }
        s.pps_fraction += pps * dt;
        const int count = static_cast<int>(s.pps_fraction);
        s.pps_fraction -= static_cast<float>(count);
        const int spawned_before = s.spawned;
        spawn_particles(s, std::min(count, std::max(max, 1)), dt);
        // Only particles actually made keep the emitter going: one that has
        // used up its MaxParticles without RespawnDeadParticles goes inactive
        // once they die, and an AutoDestroy emitter is then destroyed.
        if (s.spawned != spawned_before) alive = 1;
    }
    // LAPIFORS_PARTICLE_LOG=CLASS: an Emitter actor's ParticleEmitters, about once a second.
    static const char* plog = std::getenv("LAPIFORS_PARTICLE_LOG");
    if (plog && s.actor && s.actor->cls && std::string(name_text(s.actor->cls->name)) == plog) {
        s.log_wait -= dt;
        if (s.log_wait <= 0) {
            s.log_wait = 1;
            const auto life = r.range("LifetimeRange");
            const auto size = r.range_vector("StartSizeRange");
            std::fprintf(stderr, "particles: %s %s max %d alive %d spawned %d pps %.1f initial %.1f auto %d respawn %d life %.2f-%.2f size %.1f-%.1f shape %d coords %d disabled %d style %d tex %s\n",
                         std::string(name_text(s.actor->name)).c_str(), std::string(name_text(s.emitter->name)).c_str(), r.i("MaxParticles"), alive, s.spawned,
                         r.f("ParticlesPerSecond"), r.f("InitialParticlesPerSecond"), r.b("AutomaticInitialSpawning"), r.b("RespawnDeadParticles"),
                         life.first, life.second, size[0].first, size[0].second, r.i("StartLocationShape"), r.i("CoordinateSystem"), r.b("Disabled"), r.i("DrawStyle"),
                         r.v("Texture").o ? std::string(name_text(r.v("Texture").o->name)).c_str() : "None");
        }
    }
    // Done for good: no particles left and none to come.
    const bool can_spawn = !disabled && (r.b("RespawnDeadParticles") || s.spawned < static_cast<int>(s.particles.size()));
    if (alive == 0 && !can_spawn && (s.spawned > 0 || s.killed) && !s.inactive) {
        s.inactive = true;
        if (r.b("AutoReset")) {
            const auto wait = r.range("AutoResetTimeRange");
            s.reset_wait = std::uniform_real_distribution<float>(wait.first, std::max(wait.first, wait.second))(random_);
        }
    }
    if (s.inactive && s.reset_wait >= 0) {
        s.reset_wait -= dt;
        if (s.reset_wait < 0) reset(s);
    }
}

void ParticleSystem::tick(float dt) {
    if (!emitter_class_) return;
    for (auto& [o, s] : states_) s->seen = false;
    std::vector<Object*> done;
    for (Object* a : world_.actors) {
        if (!a->is_a(emitter_class_) || world_.prop(a, "bDeleteMe").as_bool()) continue;
        const Value& list = world_.prop(a, "Emitters");
        bool any = false, all_inactive = true;
        for (const Value& e : list.elems) {
            if (!e.o) continue;
            State& s = state(e.o, a);
            s.seen = true;
            s.actor = a;
            update(s, dt);
            any = true;
            if (!s.inactive) all_inactive = false;
        }
        if (any && all_inactive && world_.prop(a, "AutoDestroy").as_bool()) done.push_back(a);
    }
    std::erase_if(states_, [](const auto& e) { return !e.second->seen; });
    for (Object* a : done) world_.destroy(a);
}

void ParticleSystem::trigger(Object* emitter) {
    auto it = states_.find(emitter);
    if (it == states_.end()) return;
    State& s = *it->second;
    Reader r{world_, emitter};
    if (r.b("ResetOnTrigger")) reset(s);
    // A trigger switches an emitter so marked off, and on again.
    if (r.b("TriggerDisabled")) world_.prop(emitter, "Disabled") = Value::boolean(!r.b("Disabled"));
    const auto amount = r.range("SpawnOnTriggerRange");
    const float n = amount.first + (amount.second - amount.first) * std::uniform_real_distribution<float>(0, 1)(random_);
    if (n <= 0) return;
    if (r.f("SpawnOnTriggerPPS") > 0) s.trigger_spawn_left += n;
    else spawn_particles(s, static_cast<int>(n), 0);
}

void ParticleSystem::spawn(Object* emitter, int amount) {
    if (auto it = states_.find(emitter); it != states_.end()) spawn_particles(*it->second, amount, 0);
}

void ParticleSystem::kill(Object* actor) {
    // UE2 AEmitter::Kill: every emitter stops spawning (no respawn, no auto
    // reset), the particles already out live their lives, and the actor is
    // destroyed once they are gone (AutoDestroy).
    for (const Value& e : world_.prop(actor, "Emitters").elems) {
        if (!e.o) continue;
        world_.prop(e.o, "RespawnDeadParticles") = Value::boolean(false);
        world_.prop(e.o, "AutoReset") = Value::boolean(false);
        world_.prop(e.o, "ParticlesPerSecond") = Value::flt(0.0f);
        world_.prop(e.o, "InitialParticlesPerSecond") = Value::flt(0.0f);
        world_.prop(e.o, "AutomaticInitialSpawning") = Value::boolean(false);
        State& s = state(e.o, actor);
        if (!s.initialized) {
            s.initialized = true;
            reset(s);
        }
        s.killed = true;
        s.trigger_spawn_left = 0;
        s.reset_wait = -1;
    }
    world_.prop(actor, "AutoDestroy") = Value::boolean(true);
    if (kParticleLog) std::fprintf(stderr, "particles: kill %s\n", std::string(name_text(actor->name)).c_str());
}

std::size_t ParticleSystem::live_particles() const {
    std::size_t n = 0;
    for (const auto& [o, s] : states_)
        for (const auto& p : s->particles) n += p.alive;
    return n;
}

std::vector<ParticleDraw> ParticleSystem::draws() {
    std::vector<ParticleDraw> out;
    Class* sprite = world_.rt.find_class("Engine", "SpriteEmitter");
    Class* spark = world_.rt.find_class("Engine", "SparkEmitter");
    Class* mesh = world_.rt.find_class("Engine", "MeshEmitter");
    Class* beam = world_.rt.find_class("Engine", "BeamEmitter");
    for (auto& [o, sp] : states_) {
        State& s = *sp;
        if (!s.actor || world_.prop(s.actor, "bHidden").as_bool() || world_.prop(s.actor, "bDeleteMe").as_bool()) continue;
        if (s.particles.empty()) continue;
        Reader r{world_, s.emitter};
        const bool is_mesh = mesh && s.emitter->is_a(mesh);
        const bool is_beam = beam && s.emitter->is_a(beam);
        if (!is_mesh && !is_beam && !(sprite && s.emitter->is_a(sprite)) && !(spark && s.emitter->is_a(spark))) continue;
        ParticleDraw d;
        d.actor = s.actor;
        d.emitter = s.emitter;
        d.texture = world_.prop(s.emitter, "Texture").o;
        // A sprite, spark or beam emitter whose Texture was set to None (the
        // class default is S_Emitter) draws nothing; its particles still
        // live. Drawn untextured they were plain squares (the Dementor door's
        // blue light, Emitter15 on the train).
        if (!is_mesh && !d.texture) continue;
        d.static_mesh = is_mesh ? world_.prop(s.emitter, "StaticMesh").o : nullptr;
        d.draw_scale = world_.prop(s.actor, "DrawScale").as_float();
        if (d.draw_scale <= 0) d.draw_scale = 1;
        d.spark = spark && s.emitter->is_a(spark);
        d.beam = is_beam;
        d.u_subdivisions = std::max(1, r.i("TextureUSubdivisions"));
        d.v_subdivisions = std::max(1, r.i("TextureVSubdivisions"));
        d.direction = sprite && s.emitter->is_a(sprite) ? r.i("UseDirectionAs") : 0;
        if (d.direction != 0) {
            const V3 n = r.vec("ProjectionNormal");
            if (dot(n, n) > 1e-6f) d.normal = normal(n);
        }
        // EParticleDrawStyle: regular, alpha blend, modulated, translucent,
        // alpha-modulate, darken, brighten.
        switch (r.i("DrawStyle")) {
            case 0: d.blend = render::Blend::Masked; break;
            case 1: d.blend = render::Blend::Alpha; break;
            case 2: d.blend = render::Blend::Modulated; break;
            case 5: d.blend = render::Blend::Darken; break;  // dst * (1 - src)
            case 3: case 6: d.blend = render::Blend::Additive; break;
            default: d.blend = render::Blend::Alpha; break;
        }
        d.capacity = static_cast<int>(s.particles.size());
        // Size and colour over each particle's life.
        const Property* size_p = r.p("SizeScale");
        const Value& size_scale = r.v("SizeScale");
        const bool use_size = r.b("UseSizeScale") && !size_scale.elems.empty();
        const float size_repeats = std::max(1.0f, r.f("SizeScaleRepeats"));
        const Property* colour_p = r.p("ColorScale");
        const Value& colour_scale = r.v("ColorScale");
        const bool use_colour = r.b("UseColorScale") && !colour_scale.elems.empty();
        const float colour_repeats = std::max(1.0f, r.f("ColorScaleRepeats"));
        const float opacity = r.f("Opacity");
        const bool fade_out = r.b("FadeOut"), fade_in = r.b("FadeIn");
        const float fade_out_start = r.f("FadeOutStartTime"), fade_in_end = r.f("FadeInEndTime");
        const int subdivisions = d.u_subdivisions * d.v_subdivisions;
        const bool random_subdivision = r.b("UseRandomSubdivision");
        const int sub_start = r.i("SubdivisionStart");
        const int sub_end = r.i("SubdivisionEnd") > 0 ? r.i("SubdivisionEnd") : subdivisions;
        const int rotation_from = r.i("UseRotationFrom");
        V3 actor_rotation{}, rotation_offset{};
        {
            const Value& rot = world_.prop(s.actor, "Rotation");
            const Value& off = r.v("RotationOffset");
            for (std::size_t k = 0; k < 3; ++k) {
                if (k < rot.elems.size()) actor_rotation[k] = static_cast<float>(rot.elems[k].as_int()) * kRotToRad;
                if (k < off.elems.size()) rotation_offset[k] = static_cast<float>(off.elems[k].as_int()) * kRotToRad;
            }
        }
        const int coords = r.i("CoordinateSystem");
        V3 owner_location{}, owner_rotation{};
        if (coords == 1) {
            const Value& loc = world_.prop(s.actor, "Location");
            const Value& rot = world_.prop(s.actor, "Rotation");
            for (std::size_t k = 0; k < 3; ++k) {
                if (k < loc.elems.size()) owner_location[k] = loc.elems[k].as_float();
                if (k < rot.elems.size()) owner_rotation[k] = static_cast<float>(rot.elems[k].as_int()) * kRotToRad;
            }
        }
        for (const auto& p : s.particles) {
            if (!p.alive) continue;
            ParticleSprite q;
            const float t = std::clamp(p.time / p.lifetime, 0.0f, 1.0f);
            q.location = coords == 1 ? add(owner_location, p.location) : p.location;
            q.velocity = p.velocity;
            float size = 1;
            if (use_size) {
                const float st = std::fmod(t * size_repeats, 1.0f);
                size = keyed<float>(size_p, size_scale, st, 1.0f,
                                    [](const Property* in, const Value& e) { return member_f(in, e, "RelativeSize", 1); });
            }
            q.size = scale(p.start_size, size);
            q.spin = p.start_spin[0] + p.spin_rate[0] * p.time;
            if (is_mesh) {
                // UseRotationFrom: none, the actor, RotationOffset, the normal.
                if (rotation_from == 1) q.rotation = actor_rotation;
                else if (rotation_from == 2) q.rotation = rotation_offset;
                for (std::size_t k = 0; k < 3; ++k) q.rotation[k] += p.start_spin[k] + p.spin_rate[k] * p.time;
            }
            Colour4 c;
            if (use_colour) {
                const float ct = std::fmod(t * colour_repeats, 1.0f);
                c = keyed<Colour4>(colour_p, colour_scale, ct, Colour4{}, [](const Property* in, const Value& e) {
                    const Property* cp = nullptr;
                    const Value* cv = member(in, e, "Color", &cp);
                    return cv ? colour_of(cp, *cv) : Colour4{};
                });
            }
            for (std::size_t k = 0; k < 3; ++k) c.c[k] *= p.colour_multiplier[k];
            float fade = 1;
            if (fade_out && p.time > fade_out_start && p.lifetime > fade_out_start)
                fade *= 1.0f - std::clamp((p.time - fade_out_start) / (p.lifetime - fade_out_start), 0.0f, 1.0f);
            if (fade_in && fade_in_end > 0 && p.time < fade_in_end) fade *= std::clamp(p.time / fade_in_end, 0.0f, 1.0f);
            // Additive and modulated styles ignore the colours' alpha: fading
            // darkens them (towards grey for modulated, which doubles).
            const float strength = fade * opacity;
            if (d.blend == render::Blend::Additive || d.blend == render::Blend::Darken) {
                for (std::size_t k = 0; k < 3; ++k) c.c[k] *= strength;
                c.c[3] = 1;
            } else if (d.blend == render::Blend::Modulated) {
                for (std::size_t k = 0; k < 3; ++k) c.c[k] = 0.5f + (c.c[k] - 0.5f) * strength;
                c.c[3] = 1;
            } else {
                c.c[3] *= strength;
            }
            for (std::size_t k = 0; k < 4; ++k) q.colour[k] = std::clamp(c.c[k], 0.0f, 1.0f);
            if (random_subdivision)
                q.subdivision = p.subdivision;
            else if (subdivisions > 1)
                q.subdivision = std::min(sub_end - 1, sub_start + static_cast<int>(t * static_cast<float>(sub_end - sub_start)));
            if (is_beam) beam_pieces(s, static_cast<std::size_t>(&p - s.particles.data()), q, &r, d.particles);
            else d.particles.push_back(q);
        }
        if (is_beam) d.capacity = static_cast<int>(s.particles.size()) * beam_max_pieces(&r);
        out.push_back(std::move(d));
    }
    return out;
}

void particle_quads(const ParticleDraw& d, const std::array<float, 3>& eye, const std::array<float, 3>& right,
                    const std::array<float, 3>& up, std::vector<render::Vertex>& vertices, std::vector<std::uint32_t>& indices) {
    const auto n = static_cast<std::size_t>(std::max(d.capacity, 0));
    vertices.assign(n * 4, render::Vertex{});
    if (indices.size() != n * 6) {
        indices.clear();
        for (std::uint32_t i = 0; i < n; ++i)
            indices.insert(indices.end(), {i * 4, i * 4 + 1, i * 4 + 2, i * 4, i * 4 + 2, i * 4 + 3});
    }
    const float du = 1.0f / static_cast<float>(d.u_subdivisions), dv = 1.0f / static_cast<float>(d.v_subdivisions);
    for (std::size_t i = 0; i < d.particles.size() && i < n; ++i) {
        const ParticleSprite& p = d.particles[i];
        // A camera-facing sprite's texture runs down the screen's Y axis, as
        // UE2 builds it from the camera's screen axes (Y down): unspun, its
        // first row is at the bottom. The game's art allows for it (the
        // spell gesture icons start spun half a turn to stand upright).
        V3 r = right, u = scale(up, -1);
        if (d.spark || d.beam || d.direction == 1) {
            // Stretched along where it is going.
            const V3 along = normal(p.velocity);
            const V3 side = normal(cross(along, sub(p.location, eye)));
            if (dot(along, along) > 0 && dot(side, side) > 0) {
                u = along;
                r = side;
            }
        } else if (d.direction == 4 || d.direction == 5 || d.direction == 6) {
            // Lying flat, facing along the projection normal.
            const V3 helper = std::fabs(d.normal[2]) < 0.9f ? V3{0, 0, 1} : V3{1, 0, 0};
            r = normal(cross(d.normal, helper));
            u = cross(r, d.normal);
        }
        if (p.spin != 0) {
            const float cs = std::cos(p.spin), sn = std::sin(p.spin);
            const V3 r2 = add(scale(r, cs), scale(u, sn));
            const V3 u2 = sub(scale(u, cs), scale(r, sn));
            r = r2;
            u = u2;
        }
        const V3 rx = scale(r, p.size[0]), uy = scale(u, d.spark ? std::max(p.size[1], 1.0f) : p.size[1]);
        const int frame = std::max(0, p.subdivision);
        const float u0 = static_cast<float>(frame % d.u_subdivisions) * du;
        const float v0 = static_cast<float>((frame / d.u_subdivisions) % d.v_subdivisions) * dv;
        // Top left, top right, bottom right, bottom left.
        const V3 at[4] = {add(sub(p.location, rx), uy), add(add(p.location, rx), uy), sub(add(p.location, rx), uy),
                          sub(sub(p.location, rx), uy)};
        float uv[4][2] = {{u0, v0}, {u0 + du, v0}, {u0 + du, v0 + dv}, {u0, v0 + dv}};
        if (d.beam) {
            // Texture U along the beam (its far end is +uy), V across.
            const float near = p.u0, far = p.u1;
            const float beam_uv[4][2] = {{far, 0}, {far, 1}, {near, 1}, {near, 0}};
            std::copy(&beam_uv[0][0], &beam_uv[0][0] + 8, &uv[0][0]);
        }
        for (std::size_t k = 0; k < 4; ++k) {
            render::Vertex& v = vertices[i * 4 + k];
            for (std::size_t a = 0; a < 3; ++a) v.position[a] = at[k][a];
            v.uv[0] = uv[k][0];
            v.uv[1] = uv[k][1];
            for (std::size_t c = 0; c < 4; ++c) v.colour[c] = static_cast<std::uint8_t>(p.colour[c] * 255.0f + 0.5f);
        }
    }
    // Unused quads stay at the origin with no area.
}

void camera_axes(float yaw, float pitch, std::array<float, 3>& right, std::array<float, 3>& up) {
    const V3 forward{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    right = {-std::sin(yaw), std::cos(yaw), 0};
    up = cross(forward, right);
}

void register_particle_natives(Runtime& rt) {
    using Args = std::vector<Value*>;
    rt.register_native("ParticleEmitter", "Trigger", [&rt](Frame&, Object* self, Args&, Value&) {
        if (rt.world && rt.world->particles) rt.world->particles->trigger(self);
    });
    rt.register_native("ParticleEmitter", "SpawnParticle", [&rt](Frame&, Object* self, Args& a, Value&) {
        if (rt.world && rt.world->particles && !a.empty()) rt.world->particles->spawn(self, a[0]->as_int());
    });
    rt.register_native("Emitter", "Kill", [&rt](Frame&, Object* self, Args&, Value&) {
        if (rt.world && rt.world->particles) rt.world->particles->kill(self);
    });
}

}  // namespace lapifors::vm
