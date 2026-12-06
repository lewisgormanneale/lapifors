#pragma once

// Unreal Engine 2 terrain: a TerrainInfo actor's heightmap, scale and texture
// layers, read from its properties. The geometry is rebuilt from the heightmap
// rather than read from the editor's cached sectors.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package_set.h"

namespace lapifors::unreal {

struct TerrainLayer {
    ObjectRef texture = 0;
    ObjectRef alpha_map = 0;  // weights, in the texture's alpha channel
    float u_scale = 1, v_scale = 1;
    // Texture coordinates from world position: u = dot(u_plane.xyz, p) + u_plane.w.
    std::array<float, 4> u_plane{}, v_plane{};
};

struct Terrain {
    std::string name;
    std::array<float, 3> location{};
    std::array<float, 3> scale{64, 64, 64};
    int width = 0, height = 0;           // heightmap size in vertices
    std::vector<std::uint16_t> heights;  // width * height, row by row
    std::vector<TerrainLayer> layers;
    // The deco layers' density maps (where grass or rocks are scattered).
    // A texture layer painted with one of these is the editor's guide for
    // that painting, not part of the ground.
    std::vector<ObjectRef> deco_density_maps;
    std::vector<std::uint32_t> quad_visibility;  // one bit per quad, set = drawn; empty = all drawn
    std::vector<std::uint32_t> edge_turn;        // one bit per quad, set = other diagonal

    std::array<float, 3> vertex(int x, int y) const;
    bool quad_visible(int x, int y) const;
    bool quad_turned(int x, int y) const;
};

// Reads the TerrainInfo actor `ref` in `pkg` (the map); its heightmap may be in
// another package.
std::optional<Terrain> read_terrain(PackageSet& set, const Package& pkg, ObjectRef ref, std::string& error);

}  // namespace lapifors::unreal
