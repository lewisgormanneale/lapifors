#pragma once

// Fluid surfaces (Engine.FluidSurfaceInfo): water as a grid of heights that
// ripples. Ripples spread and die away as in Unreal Engine 2: noise plings
// at FluidNoiseFrequency, Pling from scripts (things touching or shooting
// the water), with FluidSpeed and FluidDamping. Drawing makes the grid into
// triangles, square or hexagonal, textured by the actor's first skin.

#include <cstdint>
#include <map>
#include <memory>
#include <random>
#include <vector>

#include "render/types.h"
#include "vm/runtime.h"

namespace lapifors::vm {

struct World;

class FluidSystem {
public:
    explicit FluidSystem(World& world);
    ~FluidSystem();
    void tick(float dt);
    // FluidSurfaceInfo.Pling: pushes the water down (or up) around a point.
    void pling(Object* fluid, const std::array<float, 3>& position, float strength, float radius);
    // The surfaces to draw.
    std::vector<Object*> surfaces();
    // A surface's vertices (in the world) and triangles; the counts stay the
    // same from frame to frame. `indices` is filled only when empty.
    bool mesh(Object* fluid, std::vector<render::Vertex>& vertices, std::vector<std::uint32_t>& indices);

    struct Surface;

private:
    World& world_;
    Class* class_ = nullptr;
    std::map<Object*, std::unique_ptr<Surface>> surfaces_;
    std::mt19937 random_{777};
    Surface* surface(Object* fluid);
    void disturb(Surface& s, int x, int y, float strength, float radius);
};

void register_fluid_natives(Runtime& rt);

}  // namespace lapifors::vm
