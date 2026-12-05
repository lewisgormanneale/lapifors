#include "unreal/model.h"

#include <cmath>

#include "unreal/object_reader.h"

// The UE2 Model layout here was worked out from this game's maps, starting from
// SurrealEngine's UE1 reader: nodes gained a sphere bound, sections and light-map
// indices; surfaces gained their plane and light-map scale and lost texture pan;
// render vertices are stored per section.

namespace lapifors::unreal {

using namespace detail;

std::optional<Model> read_model(const Package& pkg, ObjectRef ref, std::string& error) {
    try {
        std::vector<std::uint8_t> bytes;
        Model m;
        std::size_t start = open_object(pkg, ref, "Model", bytes, m.name);
        Reader r(pkg, bytes, start);

        for (auto& f : m.bounds) f = r.f32();
        r.u8();
        for (int i = 0; i < 4; ++i) r.f32();  // bounding sphere

        m.vectors = r.array<Vec3>(12, [&] { return r.vec3(); });
        m.points = r.array<Vec3>(12, [&] { return r.vec3(); });
        m.nodes = r.array<BspNode>(58, [&] {
            BspNode n;
            n.plane = r.quat();
            n.zone_mask = std::uint64_t(r.u32()) | std::uint64_t(r.u32()) << 32;
            n.flags = r.u8();
            n.vert_pool = r.index();
            n.surf = r.index();
            n.back = r.index();
            n.front = r.index();
            n.coplanar = r.index();
            n.collision_bound = r.index();
            n.render_bound = r.index();
            n.sphere = r.quat();
            for (int i = 0; i < 4; ++i) r.u32();  // unknown, always zero in this game
            n.zone = {r.u8(), r.u8()};
            n.num_vertices = r.u8();
            n.leaf = {r.i32(), r.i32()};
            n.section = r.i32();
            n.first_vertex = r.i32();
            n.light_map = r.i32();
            return n;
        });
        m.surfs = r.array<BspSurf>(32, [&] {
            BspSurf s;
            s.material = r.object();
            s.poly_flags = r.u32();
            s.base = r.index();
            s.normal = r.index();
            s.texture_u = r.index();
            s.texture_v = r.index();
            s.brush_poly = r.index();
            s.actor = r.object();
            s.plane = r.quat();
            s.light_map_scale = r.f32();
            return s;
        });
        m.verts = r.array<BspVert>(2, [&] {
            BspVert v;
            v.point = r.index();
            v.side = r.index();
            return v;
        });
        m.shared_sides = r.i32();
        std::int32_t zones = r.i32();
        if (zones < 0 || zones > 64) throw ParseError("bad zone count");
        m.zones.resize(static_cast<std::size_t>(zones));
        for (auto& z : m.zones) {
            z.actor = r.object();
            z.connectivity = std::uint64_t(r.u32()) | std::uint64_t(r.u32()) << 32;
            z.visibility = std::uint64_t(r.u32()) | std::uint64_t(r.u32()) << 32;
            z.last_render_time = r.f32();
        }
        m.polys = r.object();
        m.node_bounds = r.array<BoundingBox>(25, [&] {
            BoundingBox b;
            for (auto& f : b.box) f = r.f32();
            b.valid = r.u8() != 0;
            return b;
        });
        m.leaf_hulls = r.array<std::int32_t>(4, [&] { return r.i32(); });
        m.leaves = r.array<BspLeaf>(11, [&] {
            BspLeaf l;
            l.zone = r.index();
            l.permeating = r.index();
            l.volumetric = r.index();
            l.visible_zones = std::uint64_t(r.u32()) | std::uint64_t(r.u32()) << 32;
            return l;
        });
        m.lights = r.array<ObjectRef>(1, [&] { return r.object(); });
        m.root_outside = r.i32();
        m.linked = r.i32();
        m.sections = r.array<BspSection>(18, [&] {
            BspSection s;
            s.vertices = r.array<BspVertex>(40, [&] {
                BspVertex v;
                v.position = r.vec3();
                v.uv = {r.f32(), r.f32()};
                v.light_map_uv = {r.f32(), r.f32()};
                v.normal = r.vec3();
                return v;
            });
            s.revision = r.i32();
            s.material = r.object();
            s.num_nodes = r.i32();
            s.poly_flags = r.u32();
            s.light_map_texture = r.i32();
            return s;
        });
        return m;
    } catch (const ParseError& e) {
        error = e.what();
        return std::nullopt;
    }
}

std::vector<std::string> validate(const Model& m) {
    std::vector<std::string> problems;
    auto in = [](std::int32_t i, std::size_t n) { return i >= 0 && static_cast<std::size_t>(i) < n; };
    for (const auto& s : m.surfs) {
        if (!in(s.base, m.points.size()) || !in(s.normal, m.vectors.size()) || !in(s.texture_u, m.vectors.size()) ||
            !in(s.texture_v, m.vectors.size())) {
            problems.push_back("a surface points past the vectors or points");
            break;
        }
    }
    std::size_t drawn = 0;
    for (std::size_t i = 0; i < m.nodes.size(); ++i) {
        const auto& n = m.nodes[i];
        auto child = [&](std::int32_t c) { return c == -1 || in(c, m.nodes.size()); };
        if (!child(n.back) || !child(n.front) || !child(n.coplanar)) {
            problems.push_back("node " + std::to_string(i) + " has a bad child");
            break;
        }
        if (!in(n.surf, m.surfs.size())) {
            problems.push_back("node " + std::to_string(i) + " has a bad surface");
            break;
        }
        if (n.num_vertices == 0) continue;
        if (n.vert_pool < 0 || static_cast<std::size_t>(n.vert_pool) + n.num_vertices > m.verts.size()) {
            problems.push_back("node " + std::to_string(i) + " runs past the vertex pool");
            break;
        }
        bool points_ok = true;
        for (int k = 0; k < n.num_vertices; ++k) points_ok &= in(m.verts[static_cast<std::size_t>(n.vert_pool + k)].point, m.points.size());
        if (!points_ok) {
            problems.push_back("node " + std::to_string(i) + " uses a point that does not exist");
            break;
        }
        if (n.section >= 0) {
            if (!in(n.section, m.sections.size()) ||
                static_cast<std::size_t>(n.first_vertex) + n.num_vertices >
                    m.sections[static_cast<std::size_t>(n.section)].vertices.size()) {
                problems.push_back("node " + std::to_string(i) + " runs past its section's vertices");
                break;
            }
            ++drawn;
        }
    }
    for (const auto& s : m.sections) {
        for (const auto& v : s.vertices) {
            if (!std::isfinite(v.position[0]) || !std::isfinite(v.position[1]) || !std::isfinite(v.position[2])) {
                problems.push_back("a section vertex is not finite");
                return problems;
            }
        }
    }
    (void)drawn;
    return problems;
}

std::optional<Level> read_level(const Package& pkg, std::string& error) {
    ObjectRef ref = pkg.find_export("myLevel", "Level");
    if (ref <= 0) {
        for (std::size_t i = 0; i < pkg.exports().size() && ref <= 0; ++i)
            if (pkg.export_class(pkg.exports()[i]) == "Level") ref = static_cast<ObjectRef>(i + 1);
    }
    if (ref <= 0) {
        error = "the package has no Level object (not a map?)";
        return std::nullopt;
    }
    try {
        std::vector<std::uint8_t> bytes;
        std::string name;
        std::size_t start = open_object(pkg, ref, "Level", bytes, name);
        Reader r(pkg, bytes, start);
        Level l;
        std::int32_t count = r.i32();
        std::int32_t max = r.i32();
        if (count < 0 || max < count || count > (1 << 20)) throw ParseError("bad actor count");
        l.actors.resize(static_cast<std::size_t>(count));
        for (auto& a : l.actors) a = r.object();
        l.url_protocol = r.fstring();
        l.url_host = r.fstring();
        l.url_map = r.fstring();
        l.url_portal = r.fstring();
        l.url_options = r.array<std::string>(1, [&] { return r.fstring(); });
        l.url_port = r.i32();
        r.i32();  // URL valid
        l.model = r.object();
        if (l.model <= 0) throw ParseError("the level has no BSP model");
        return l;
    } catch (const ParseError& e) {
        error = e.what();
        return std::nullopt;
    }
}

bool drawable(const Model& m, const BspNode& n) {
    if (n.num_vertices < 3 || n.section < 0 || n.surf < 0 || static_cast<std::size_t>(n.surf) >= m.surfs.size())
        return false;
    const auto flags = m.surfs[static_cast<std::size_t>(n.surf)].poly_flags;
    return !(flags & (kPolyInvisible | kPolyPortal | kPolyFakeBackdrop));
}

}  // namespace lapifors::unreal
