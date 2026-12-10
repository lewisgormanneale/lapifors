#pragma once

// Particle emitters (Engine.Emitter and its ParticleEmitter subobjects:
// sprite, spark, mesh and beam emitters), simulated the way Unreal Engine 2
// does from the emitters' own properties: spawning, lifetime, movement,
// size, colour and fading, spin and texture subdivisions. The simulation
// runs with the world; drawing turns each emitter's particles into quads
// that face the camera.

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <random>
#include <vector>

#include "render/types.h"
#include "vm/runtime.h"

namespace lapifors::vm {

struct World;

// One particle as drawn: where it is (in the world), its half size, spin,
// colour (0..1, alpha included) and texture subdivision.
struct ParticleSprite {
    std::array<float, 3> location{};
    std::array<float, 3> velocity{};
    std::array<float, 3> size{};  // half extents
    float spin = 0;               // radians
    std::array<float, 3> rotation{};  // a mesh particle's pitch, yaw, roll (radians)
    std::array<float, 4> colour{1, 1, 1, 1};
    int subdivision = 0;
    // A beam's piece: texture U runs from u0 at the near end to u1 at the
    // far end (along its velocity), V across.
    float u0 = 0, u1 = 1;
};

// One ParticleEmitter's particles this frame, and how to draw them.
struct ParticleDraw {
    Object* actor = nullptr;    // the Emitter actor
    Object* emitter = nullptr;  // the ParticleEmitter
    Object* texture = nullptr;
    Object* static_mesh = nullptr;  // a MeshEmitter's mesh
    float draw_scale = 1;           // the Emitter actor's DrawScale (mesh particles are sized by it too)
    render::Blend blend = render::Blend::Alpha;
    int u_subdivisions = 1, v_subdivisions = 1;
    int direction = 0;  // SpriteEmitter.UseDirectionAs
    std::array<float, 3> normal{0, 0, 1};  // for facing along a normal
    bool spark = false;                    // drawn as streaks along their velocity
    bool beam = false;                     // BeamEmitter: pieces of a strip from each particle to its end point
    int capacity = 0;                      // MaxParticles: the most there can be
    std::vector<ParticleSprite> particles;
};

class ParticleSystem {
public:
    explicit ParticleSystem(World& world);
    ~ParticleSystem();
    void tick(float dt);
    // The natives: ParticleEmitter.Trigger and SpawnParticle, Emitter.Kill.
    void trigger(Object* emitter);
    void spawn(Object* emitter, int amount);
    void kill(Object* actor);
    // Every visible emitter's particles.
    std::vector<ParticleDraw> draws();
    std::size_t live_particles() const;

    struct State;

private:
    World& world_;
    Class* emitter_class_ = nullptr;
    std::map<Object*, std::unique_ptr<State>> states_;  // by ParticleEmitter
    std::mt19937 random_{12345};
    State& state(Object* emitter, Object* actor);
    void update(State& s, float dt);
    void spawn_particles(State& s, int count, float spread_dt);
    void reset(State& s);
    // BeamEmitter (reader: the emitter's property Reader).
    void pick_beam_end(State& s, std::size_t index, const void* reader);
    void beam_pieces(State& s, std::size_t index, const ParticleSprite& look, const void* reader, std::vector<ParticleSprite>& out);
    static int beam_max_pieces(const void* reader);
    using V3 = std::array<float, 3>;
    V3 line_point(State& s);  // KW PTLS_Line start location
};

// Quads for one emitter's particles facing a camera with these axes, with
// texture coordinates for their subdivisions: always `capacity` quads (4
// vertices each), unused ones collapsed to nothing, so that a mesh made once
// can be refilled every frame. `indices` is filled only when empty.
void particle_quads(const ParticleDraw& d, const std::array<float, 3>& eye, const std::array<float, 3>& right,
                    const std::array<float, 3>& up, std::vector<render::Vertex>& vertices, std::vector<std::uint32_t>& indices);

// The camera's right and up directions for a view turned by yaw and pitch
// (radians), in Unreal's axes.
void camera_axes(float yaw, float pitch, std::array<float, 3>& right, std::array<float, 3>& up);

void register_particle_natives(Runtime& rt);

}  // namespace lapifors::vm
