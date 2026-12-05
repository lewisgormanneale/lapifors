#pragma once

// Level geometry: Unreal Engine 2 Model (BSP) objects, and the Level object that
// lists a map's actors and names its BSP model.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package.h"
#include "unreal/skeletal.h"  // Vec3

namespace lapifors::unreal {

using Plane = std::array<float, 4>;  // x, y, z, w: dot(normal, p) = w

struct BspNode {
    Plane plane{};
    std::uint64_t zone_mask = 0;
    std::uint8_t flags = 0;
    std::int32_t vert_pool = 0;  // first entry in Model::verts
    std::int32_t surf = 0;       // index into Model::surfs
    std::int32_t back = -1, front = -1, coplanar = -1;
    std::int32_t collision_bound = -1, render_bound = -1;
    std::array<float, 4> sphere{};  // exclusive sphere bound: centre, radius
    std::array<std::uint8_t, 2> zone{};
    std::uint8_t num_vertices = 0;
    std::array<std::int32_t, 2> leaf{-1, -1};
    std::int32_t section = -1;     // index into Model::sections
    std::int32_t first_vertex = 0; // first vertex in that section's vertex list
    std::int32_t light_map = -1;
};

// Surface flags (EPolyFlags) that matter for drawing.
enum PolyFlags : std::uint32_t {
    kPolyInvisible = 0x00000001,
    kPolyMasked = 0x00000002,
    kPolyTranslucent = 0x00000004,
    kPolyNotSolid = 0x00000008,
    kPolyPortal = 0x04000000,
    kPolyTwoSided = 0x00000100,
    kPolyFakeBackdrop = 0x00000080,
};

struct BspSurf {
    ObjectRef material = 0;
    std::uint32_t poly_flags = 0;
    std::int32_t base = 0;     // index into Model::points: texture origin
    std::int32_t normal = 0;   // index into Model::vectors
    std::int32_t texture_u = 0, texture_v = 0;  // indices into Model::vectors
    std::int32_t brush_poly = -1;
    ObjectRef actor = 0;       // the brush this surface came from
    Plane plane{};
    float light_map_scale = 0;
};

struct BspVert {
    std::int32_t point = 0;  // index into Model::points
    std::int32_t side = 0;
};

struct ZoneProperties {
    ObjectRef actor = 0;
    std::uint64_t connectivity = 0;
    std::uint64_t visibility = 0;
    float last_render_time = 0;
};

struct BoundingBox {
    std::array<float, 6> box{};  // min xyz, max xyz
    bool valid = false;
};

struct BspLeaf {
    std::int32_t zone = 0;
    std::int32_t permeating = -1;  // index into Model::lights
    std::int32_t volumetric = -1;
    std::uint64_t visible_zones = 0;
};

// Render vertices, built by the editor per section (material and flags).
struct BspVertex {
    Vec3 position{};
    std::array<float, 2> uv{};
    std::array<float, 2> light_map_uv{};
    Vec3 normal{};
};

struct BspSection {
    std::vector<BspVertex> vertices;
    std::int32_t revision = 0;
    ObjectRef material = 0;
    std::int32_t num_nodes = 0;
    std::uint32_t poly_flags = 0;
    std::int32_t light_map_texture = -1;
};

struct Model {
    std::string name;
    std::array<float, 6> bounds{};
    std::vector<Vec3> vectors;
    std::vector<Vec3> points;
    std::vector<BspNode> nodes;
    std::vector<BspSurf> surfs;
    std::vector<BspVert> verts;
    std::int32_t shared_sides = 0;
    std::vector<ZoneProperties> zones;
    ObjectRef polys = 0;
    std::vector<BoundingBox> node_bounds;
    std::vector<std::int32_t> leaf_hulls;
    std::vector<BspLeaf> leaves;
    std::vector<ObjectRef> lights;
    std::int32_t root_outside = 0;
    std::int32_t linked = 0;
    std::vector<BspSection> sections;
    // Light maps and their textures follow in the file; they are read when
    // lighting is implemented.
};

std::optional<Model> read_model(const Package& pkg, ObjectRef ref, std::string& error);
std::vector<std::string> validate(const Model& model);

// Whether a node is a visible polygon: it has render vertices and its surface
// is not invisible, a portal or a fake backdrop.
bool drawable(const Model& model, const BspNode& node);

struct Level {
    std::vector<ObjectRef> actors;  // 0 entries are empty slots
    std::string url_protocol, url_host, url_map, url_portal;
    std::vector<std::string> url_options;
    std::int32_t url_port = 0;
    ObjectRef model = 0;
};

// Reads the package's Level object ("myLevel").
std::optional<Level> read_level(const Package& pkg, std::string& error);

}  // namespace lapifors::unreal
