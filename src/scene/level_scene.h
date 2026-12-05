#pragma once

// Builds a drawable scene from a map: the level's BSP surfaces, terrain and
// every static mesh actor, with their materials resolved to decoded textures.
// Needs no GPU; the fly-through view uploads the result.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "render/types.h"
#include "unreal/material.h"

namespace lapifors::scene {

struct SceneTexture {
    std::string name;
    unreal::RgbaImage image;
};

struct SceneMesh {
    std::string name;
    std::vector<render::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    int texture = -1;  // into Scene::textures; -1 draws untextured
    unreal::BlendMode blend = unreal::BlendMode::Opaque;
};

struct SceneDraw {
    std::size_t mesh = 0;
    render::Mat4 transform;
};

struct SceneStats {
    std::size_t bsp_triangles = 0;
    std::size_t static_mesh_actors = 0;
    std::size_t static_mesh_triangles = 0;  // summed over every actor
    std::size_t terrains = 0;
    std::size_t terrain_triangles = 0;  // summed over layers
    std::size_t missing_materials = 0;
    std::size_t skipped_actors = 0;
};

struct Scene {
    std::vector<SceneTexture> textures;
    std::vector<SceneMesh> meshes;
    std::vector<SceneDraw> draws;
    std::array<float, 6> bounds{};  // min xyz, max xyz of the BSP
    std::array<float, 3> start{};   // a player start, or the middle of the level
    float start_yaw = 0;            // radians
    SceneStats stats;
    std::vector<std::string> warnings;  // first few problems, for diagnostics
};

// Loads the map at `path`. Packages it uses are looked up in the game data
// folder that holds it.
std::optional<Scene> build_level_scene(const std::filesystem::path& path, std::string& error);

}  // namespace lapifors::scene
