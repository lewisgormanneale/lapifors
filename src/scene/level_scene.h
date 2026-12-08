#pragma once

// Builds a drawable scene from a map: the level's BSP surfaces, terrain and
// every static mesh actor, with their materials resolved to decoded textures.
// Needs no GPU; the fly-through view uploads the result.

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "render/types.h"
#include "unreal/material.h"

namespace lapifors::scene {

struct SceneTexture {
    std::string name;
    unreal::RgbaImage image;
    float pan_u = 0, pan_v = 0;  // TexPanner scrolling, textures per second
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
    std::size_t terrain_guide_layers = 0;  // deco painting guides left out
    std::size_t missing_materials = 0;
    std::size_t skipped_actors = 0;
    std::size_t skinned_sections = 0;      // static mesh sections drawn with an actor's Skins
    std::vector<std::string> blended_bsp;  // BSP sections drawn see-through by their poly flags: "material (blend)"
};

// A zone's distance fog (ZoneInfo.bDistanceFog and friends).
struct ZoneFog {
    bool enabled = false;
    std::array<float, 3> colour{};  // 0..1
    float start = 3000, end = 8000;
};

// What finding a point's zone needs from a BSP node.
struct ZoneNode {
    std::array<float, 4> plane{};  // dot(normal, p) = w
    std::int32_t front = -1, back = -1;
    std::array<std::uint8_t, 2> zone{};  // back, front
};

// A MaterialSwitch some surfaces show through: the scene texture for each of
// its materials, and the meshes that show it.
struct MaterialSwitchSlot {
    unreal::ObjectHandle object;
    std::string path;  // Package.Group.Name, to find the switch the game runs
    std::vector<int> textures;
    std::vector<std::size_t> meshes;
};

struct Scene {
    std::vector<SceneTexture> textures;
    std::vector<SceneMesh> meshes;
    std::vector<SceneDraw> draws;
    // Each static mesh actor's draws, by the actor's name (so that a viewer
    // can move the ones that move, such as doors).
    std::map<std::string, std::vector<std::size_t>> actor_draws;
    std::array<float, 6> bounds{};  // min xyz, max xyz of the BSP
    std::array<float, 3> start{};   // a player start, or the middle of the level
    float start_yaw = 0;            // radians
    std::vector<ZoneNode> zone_tree;  // the BSP's nodes
    std::vector<ZoneFog> zone_fog;    // by zone number
    std::vector<bool> zone_is_sky;    // by zone number: a SkyZoneInfo's zone
    // Where the sky is seen from (the level's SkyZoneInfo), if it has one.
    std::optional<std::array<float, 3>> sky;
    std::vector<MaterialSwitchSlot> material_switches;
    SceneStats stats;
    std::vector<std::string> warnings;  // first few problems, for diagnostics
};

// Points each switched surface at its switch's current material, as
// `current` gives it for each of scene.material_switches
// (MaterialSwitch.Current in the running level).
void apply_material_switches(Scene& scene, const std::function<int(std::size_t)>& current);

// The zone a point is in (0 when the BSP has none), as Unreal's PointRegion
// finds it.
int zone_at(const Scene& scene, const std::array<float, 3>& point);
// The fog where a point is, or nullptr when that zone has none.
const ZoneFog* fog_at(const Scene& scene, const std::array<float, 3>& point);

// Unreal's surface styles as the renderer's blends.
inline render::Blend render_blend(unreal::BlendMode b) {
    switch (b) {
        case unreal::BlendMode::Masked: return render::Blend::Masked;
        case unreal::BlendMode::Translucent: return render::Blend::Translucent;
        case unreal::BlendMode::Modulated: return render::Blend::Modulated;
        case unreal::BlendMode::Alpha: return render::Blend::Alpha;
        default: return render::Blend::Opaque;
    }
}

// Where the sky is seen from for an eye at `eye`: the sky zone, unless the
// eye is in it already (or the level has none).
std::optional<std::array<float, 3>> sky_eye(const Scene& scene, const std::array<float, 3>& eye);

// Loads the map at `path`. Packages it uses are looked up in the game data
// folder that holds it.
std::optional<Scene> build_level_scene(const std::filesystem::path& path, std::string& error);

}  // namespace lapifors::scene
