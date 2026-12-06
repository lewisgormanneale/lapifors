#include "unreal/terrain.h"

#include <cstring>

#include "unreal/properties.h"
#include "unreal/texture.h"

namespace lapifors::unreal {

namespace {

bool bit(const std::vector<std::uint32_t>& bits, std::size_t i, bool fallback) {
    if (i / 32 >= bits.size()) return fallback;
    return (bits[i / 32] >> (i % 32)) & 1u;
}

std::array<float, 4> plane(const PropertyList& matrix, const Package& pkg, const char* name) {
    std::array<float, 4> out{};
    if (auto p = matrix.struct_value(pkg, name))
        out = {p->get_float("X"), p->get_float("Y"), p->get_float("Z"), p->get_float("W")};
    return out;
}

}  // namespace

std::array<float, 3> Terrain::vertex(int x, int y) const {
    const float h = static_cast<float>(heights[static_cast<std::size_t>(y) * width + x]);
    return {location[0] + (static_cast<float>(x) - static_cast<float>(width) / 2) * scale[0],
            location[1] + (static_cast<float>(y) - static_cast<float>(height) / 2) * scale[1],
            location[2] + (h - 32768.0f) / 256.0f * scale[2]};
}

bool Terrain::quad_visible(int x, int y) const {
    return bit(quad_visibility, static_cast<std::size_t>(y) * width + x, true);
}

bool Terrain::quad_turned(int x, int y) const {
    return bit(edge_turn, static_cast<std::size_t>(y) * width + x, false);
}

std::optional<Terrain> read_terrain(PackageSet& set, const Package& pkg, ObjectRef ref, std::string& error) {
    if (ref <= 0 || static_cast<std::size_t>(ref) > pkg.exports().size()) {
        error = "bad terrain reference";
        return std::nullopt;
    }
    const ExportEntry& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
    std::vector<std::uint8_t> bytes;
    if (!pkg.read_export_data(e, bytes)) {
        error = "cannot read the terrain";
        return std::nullopt;
    }
    auto start = skip_object_header(e, bytes);
    std::optional<PropertyList> props;
    if (start) props = read_properties(pkg, bytes, *start, error);
    if (!props) return std::nullopt;

    Terrain t;
    t.name = pkg.object_path(ref);
    t.location = props->get_vector("Location");
    t.scale = props->get_vector("TerrainScale", {64, 64, 64});

    ObjectHandle map = set.resolve(pkg, props->get_object("TerrainMap"));
    if (!map) {
        error = "heightmap not found";
        return std::nullopt;
    }
    auto tex = read_texture(*map.pkg, map.ref, error);
    if (!tex) return std::nullopt;
    if (tex->format != TextureFormat::G16 || tex->mips.empty()) {
        error = std::string("heightmap is ") + texture_format_name(tex->format) + ", expected G16";
        return std::nullopt;
    }
    const Mipmap& top = tex->mips[0];
    t.width = top.width;
    t.height = top.height;
    if (t.width < 2 || t.height < 2 || top.data.size() < static_cast<std::size_t>(t.width) * t.height * 2) {
        error = "heightmap has no data";
        return std::nullopt;
    }
    t.heights.resize(static_cast<std::size_t>(t.width) * t.height);
    std::memcpy(t.heights.data(), top.data.data(), t.heights.size() * 2);

    for (std::int32_t i = 0; i < 32; ++i) {
        auto layer = props->struct_value(pkg, "Layers", i);
        if (!layer) continue;
        TerrainLayer l;
        l.texture = layer->get_object("Texture");
        if (!l.texture) continue;
        l.alpha_map = layer->get_object("AlphaMap");
        l.u_scale = layer->get_float("UScale", 1);
        l.v_scale = layer->get_float("VScale", 1);
        if (auto m = layer->struct_value(pkg, "TerrainMatrix")) {
            const auto x = plane(*m, pkg, "XPlane"), y = plane(*m, pkg, "YPlane"), w = plane(*m, pkg, "WPlane");
            l.u_plane = {x[0], y[0], 0, w[0]};
            l.v_plane = {x[1], y[1], 0, w[1]};
        }
        if (l.u_plane[0] == 0 && l.u_plane[1] == 0) {
            // No editor matrix: tile once per UScale terrain quads.
            l.u_plane = {1.0f / (t.scale[0] * l.u_scale), 0, 0, 0};
            l.v_plane = {0, 1.0f / (t.scale[1] * l.v_scale), 0, 0};
        }
        t.layers.push_back(l);
    }
    for (std::int32_t i = 0; i < 32; ++i)
        if (auto deco = props->struct_value(pkg, "DecoLayers", i))
            if (ObjectRef m = deco->get_object("DensityMap")) t.deco_density_maps.push_back(m);
    for (auto v : props->int_array("QuadVisibilityBitmap")) t.quad_visibility.push_back(static_cast<std::uint32_t>(v));
    for (auto v : props->int_array("EdgeTurnBitmap")) t.edge_turn.push_back(static_cast<std::uint32_t>(v));
    return t;
}

}  // namespace lapifors::unreal
