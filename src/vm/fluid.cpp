#include "vm/fluid.h"

#include <algorithm>
#include <cmath>

#include "vm/names.h"
#include "vm/world.h"

namespace lapifors::vm {

struct FluidSystem::Surface {
    int nx = 0, ny = 0;
    float spacing = 24;
    bool hex = true;
    std::vector<float> height, previous;
    std::vector<bool> clamped;
    float step_time = 0;   // simulation time not yet stepped
    float noise_due = 0;   // noise plings owed
    bool seen = false;
    // Where vertex (x, y) is, from the grid's centre.
    std::array<float, 2> offset(int x, int y) const {
        const float row = hex ? spacing * 0.8660254f : spacing;
        const float shift = hex && (y & 1) ? spacing * 0.5f : 0.0f;
        return {(static_cast<float>(x) - static_cast<float>(nx - 1) * 0.5f) * spacing + shift,
                (static_cast<float>(y) - static_cast<float>(ny - 1) * 0.5f) * row};
    }
};

FluidSystem::FluidSystem(World& world) : world_(world) { class_ = world_.rt.find_class("Engine", "FluidSurfaceInfo"); }

FluidSystem::~FluidSystem() = default;

FluidSystem::Surface* FluidSystem::surface(Object* fluid) {
    auto& s = surfaces_[fluid];
    const int nx = std::clamp(world_.prop(fluid, "FluidXSize").as_int(), 2, 512);
    const int ny = std::clamp(world_.prop(fluid, "FluidYSize").as_int(), 2, 512);
    if (!s || s->nx != nx || s->ny != ny) {
        s = std::make_unique<Surface>();
        s->nx = nx;
        s->ny = ny;
        const auto n = static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny);
        s->height.assign(n, 0);
        s->previous.assign(n, 0);
        s->clamped.assign(n, false);
        // ClampBitmap: one bit per vertex, held still.
        const Value& bits = world_.prop(fluid, "ClampBitmap");
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t word = i / 32;
            if (word < bits.elems.size())
                s->clamped[i] = (static_cast<std::uint32_t>(bits.elems[word].as_int()) >> (i % 32)) & 1u;
        }
    }
    s->spacing = world_.prop(fluid, "FluidGridSpacing").as_float();
    if (s->spacing <= 0) s->spacing = 24;
    s->hex = world_.prop(fluid, "FluidGridType").as_int() == 1;
    return s.get();
}

void FluidSystem::tick(float dt) {
    if (!class_) return;
    for (auto& [o, s] : surfaces_) s->seen = false;
    for (Object* a : world_.actors) {
        if (!a->is_a(class_) || world_.prop(a, "bDeleteMe").as_bool()) continue;
        Surface* s = surface(a);
        s->seen = true;
        // Noise: random plings, FluidNoiseFrequency a second.
        const Value& noise = world_.prop(a, "FluidNoiseStrength");
        float lo = 0, hi = 0;
        if (noise.elems.size() >= 2) {
            lo = noise.elems[0].as_float();
            hi = noise.elems[1].as_float();
        }
        s->noise_due += world_.prop(a, "FluidNoiseFrequency").as_float() * dt;
        int plings = 0;
        while (s->noise_due >= 1 && plings < 64) {
            s->noise_due -= 1;
            ++plings;
            const int x = std::uniform_int_distribution<int>(0, s->nx - 1)(random_);
            const int y = std::uniform_int_distribution<int>(0, s->ny - 1)(random_);
            disturb(*s, x, y, std::uniform_real_distribution<float>(std::min(lo, hi), std::max(lo, hi))(random_), s->spacing * 1.5f);
        }
        if (plings == 64) s->noise_due = 0;
        // The waves: fixed steps of the wave equation, losing FluidDamping a second.
        const float rate = world_.prop(a, "UpdateRate").as_float();
        const float step_dt = 1.0f / (rate > 1 ? rate : 50.0f);
        const float speed = world_.prop(a, "FluidSpeed").as_float();
        const float damping = std::clamp(world_.prop(a, "FluidDamping").as_float(), 0.0f, 50.0f);
        const float c2 = std::min(0.45f, (speed * step_dt / s->spacing) * (speed * step_dt / s->spacing));
        s->step_time = std::min(s->step_time + dt, 0.25f);
        std::vector<float> next(s->height.size());
        while (s->step_time >= step_dt) {
            s->step_time -= step_dt;
            const float keep = std::max(0.0f, 1.0f - damping * step_dt);
            for (int y = 0; y < s->ny; ++y)
                for (int x = 0; x < s->nx; ++x) {
                    const std::size_t i = static_cast<std::size_t>(y) * s->nx + x;
                    if (s->clamped[i]) {
                        next[i] = 0;
                        continue;
                    }
                    auto at = [&](int xx, int yy) {
                        if (xx < 0 || yy < 0 || xx >= s->nx || yy >= s->ny) return 0.0f;
                        return s->height[static_cast<std::size_t>(yy) * s->nx + xx];
                    };
                    const float h = s->height[i];
                    const float around = at(x - 1, y) + at(x + 1, y) + at(x, y - 1) + at(x, y + 1);
                    next[i] = (2 * h - s->previous[i] + c2 * (around - 4 * h)) * keep;
                }
            s->previous.swap(s->height);
            s->height.swap(next);
        }
    }
    std::erase_if(surfaces_, [](const auto& e) { return !e.second->seen; });
}

void FluidSystem::pling(Object* fluid, const std::array<float, 3>& position, float strength, float radius) {
    auto it = surfaces_.find(fluid);
    if (it == surfaces_.end()) return;
    Surface& s = *it->second;
    const Value& loc = world_.prop(fluid, "Location");
    if (loc.elems.size() < 3) return;
    const float px = position[0] - loc.elems[0].as_float(), py = position[1] - loc.elems[1].as_float();
    if (radius <= 0) radius = s.spacing * 1.5f;
    // The nearest vertex, roughly: the grid is regular.
    const float row = s.hex ? s.spacing * 0.8660254f : s.spacing;
    const int y = static_cast<int>(std::lround(py / row + static_cast<float>(s.ny - 1) * 0.5f));
    const int x = static_cast<int>(std::lround(px / s.spacing + static_cast<float>(s.nx - 1) * 0.5f));
    disturb(s, x, y, strength, radius);
}

// A push on the water's speed around a vertex, smoothly less further out
// (plings strike the surface; the waves carry it away).
void FluidSystem::disturb(Surface& s, int cx, int cy, float strength, float radius) {
    constexpr float kImpulse = 0.004f;
    const auto centre = s.offset(std::clamp(cx, 0, s.nx - 1), std::clamp(cy, 0, s.ny - 1));
    for (int y = 0; y < s.ny; ++y)
        for (int x = 0; x < s.nx; ++x) {
            const auto o = s.offset(x, y);
            const float d = std::hypot(o[0] - centre[0], o[1] - centre[1]);
            if (d > radius) continue;
            const std::size_t i = static_cast<std::size_t>(y) * s.nx + x;
            const float k = 0.5f + 0.5f * std::cos(3.14159265f * d / radius);
            if (!s.clamped[i]) s.previous[i] -= strength * kImpulse * k;
        }
}

std::vector<Object*> FluidSystem::surfaces() {
    std::vector<Object*> out;
    for (const auto& [o, s] : surfaces_)
        if (!world_.prop(o, "bHidden").as_bool()) out.push_back(o);
    return out;
}

bool FluidSystem::mesh(Object* fluid, std::vector<render::Vertex>& vertices, std::vector<std::uint32_t>& indices) {
    auto it = surfaces_.find(fluid);
    if (it == surfaces_.end()) return false;
    const Surface& s = *it->second;
    const Value& loc = world_.prop(fluid, "Location");
    if (loc.elems.size() < 3) return false;
    const float ox = loc.elems[0].as_float(), oy = loc.elems[1].as_float(), oz = loc.elems[2].as_float();
    const float scale = world_.prop(fluid, "FluidHeightScale").as_float();
    const float u_tiles = world_.prop(fluid, "UTiles").as_float(), v_tiles = world_.prop(fluid, "VTiles").as_float();
    const float u_offset = world_.prop(fluid, "UOffset").as_float(), v_offset = world_.prop(fluid, "VOffset").as_float();
    // FluidColor (bytes B, G, R, A); none set draws white.
    std::array<std::uint8_t, 4> colour{255, 255, 255, 255};
    {
        Property* p = world_.find_prop(fluid->cls, intern("FluidColor"));
        const Value& c = world_.prop(fluid, "FluidColor");
        if (p && p->struct_type) {
            auto member = [&](const char* n) -> int {
                const Property* m = p->struct_type->find_property(intern(n));
                return m && static_cast<std::size_t>(m->slot) < c.elems.size() ? c.elems[static_cast<std::size_t>(m->slot)].as_int() : -1;
            };
            const int r = member("R"), g = member("G"), b = member("B"), a = member("A");
            if (r >= 0 && (r | g | b | a) != 0)
                colour = {static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g), static_cast<std::uint8_t>(b),
                          static_cast<std::uint8_t>(a > 0 ? a : 255)};
        }
    }
    vertices.resize(s.height.size());
    const float du = u_tiles != 0 ? u_tiles : 1.0f, dv = v_tiles != 0 ? v_tiles : 1.0f;
    for (int y = 0; y < s.ny; ++y)
        for (int x = 0; x < s.nx; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * s.nx + x;
            const auto o = s.offset(x, y);
            render::Vertex& v = vertices[i];
            v.position[0] = ox + o[0];
            v.position[1] = oy + o[1];
            v.position[2] = oz + s.height[i] * scale;
            v.uv[0] = static_cast<float>(x) / static_cast<float>(s.nx - 1) * du + u_offset;
            v.uv[1] = static_cast<float>(y) / static_cast<float>(s.ny - 1) * dv + v_offset;
            // A little shading from the slope, so the ripples show.
            const float left = x > 0 ? s.height[i - 1] : s.height[i];
            const float right = x + 1 < s.nx ? s.height[i + 1] : s.height[i];
            const float slope = (right - left) * scale / (2 * s.spacing);
            const float light = std::clamp(0.85f + slope * 2.0f, 0.55f, 1.0f);
            for (std::size_t k = 0; k < 3; ++k) v.colour[k] = static_cast<std::uint8_t>(colour[k] * light);
            v.colour[3] = colour[3];
        }
    if (indices.empty())
        for (int y = 0; y + 1 < s.ny; ++y)
            for (int x = 0; x + 1 < s.nx; ++x) {
                const auto a = static_cast<std::uint32_t>(y * s.nx + x), b = a + 1;
                const auto c = a + static_cast<std::uint32_t>(s.nx), d = c + 1;
                indices.insert(indices.end(), {a, b, d, a, d, c});
            }
    return true;
}

void register_fluid_natives(Runtime& rt) {
    using Args = std::vector<Value*>;
    rt.register_native("FluidSurfaceInfo", "Pling", [&rt](Frame& f, Object* self, Args& a, Value&) {
        if (!rt.world || !rt.world->fluids || a.size() < 2 || a[0]->elems.size() < 3) return;
        const std::array<float, 3> at{a[0]->elems[0].as_float(), a[0]->elems[1].as_float(), a[0]->elems[2].as_float()};
        const float radius = a.size() > 2 && !(f.omitted & 4) ? a[2]->as_float() : 0.0f;
        rt.world->fluids->pling(self, at, a[1]->as_float(), radius);
    });
}

}  // namespace lapifors::vm
