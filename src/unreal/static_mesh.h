#pragma once

// Reads Unreal Engine 2 StaticMesh objects: the render data (sections,
// vertices, colours, UVs, indices) and the materials each section uses.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package.h"

namespace lapifors::unreal {

struct StaticMeshSection {
    bool is_strip = false;
    std::uint16_t first_index = 0;
    std::uint16_t min_vertex = 0;
    std::uint16_t max_vertex = 0;
    std::uint16_t num_triangles = 0;   // as authored; can include triangles later removed
    std::uint16_t num_primitives = 0;  // triangles actually in the index buffer: draw these
};

struct StaticMeshVertex {
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
};

struct StaticMesh {
    std::string name;
    std::array<float, 6> bounds{};  // min xyz, max xyz
    std::array<float, 4> sphere{};   // centre xyz, radius
    std::vector<StaticMeshSection> sections;
    std::vector<StaticMeshVertex> vertices;
    std::vector<std::array<std::uint8_t, 4>> colours;  // RGBA per vertex (may be empty)
    std::vector<std::vector<std::array<float, 2>>> uv_sets;
    std::vector<std::uint16_t> indices;
    std::vector<ObjectRef> materials;  // one per section (0 if none)
};

std::optional<StaticMesh> read_static_mesh(const Package& pkg, ObjectRef ref, std::string& error);

}  // namespace lapifors::unreal
