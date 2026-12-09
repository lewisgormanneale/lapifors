// `lapifors level`: read a map's level and BSP geometry, check it, and export it.

#include "app/commands.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "platform/paths.h"
#include "platform/text.h"
#include "scene/level_scene.h"
#include "unreal/bsp_trace.h"
#include "unreal/model.h"
#include "unreal/package.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using namespace unreal;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors level <map.unr> [--obj FILE] [--scene] [--trace X Y Z X Y Z]...\n"
                 "       lapifors level --scan <folder>\n"
                 "\n"
                 "Reads a map's level and BSP geometry and checks it. --obj writes the visible\n"
                 "BSP surfaces as a Wavefront .obj file. --scene builds what `lapifors fly` draws\n"
                 "(BSP, static mesh actors, textures) and reports on it. --trace reports where a\n"
                 "line between two points first meets solid BSP. --scan checks every map under\n"
                 "a folder.\n");
    return 1;
}

std::size_t triangle_count(const Model& m) {
    std::size_t n = 0;
    for (const auto& node : m.nodes)
        if (drawable(m, node)) n += node.num_vertices - 2u;
    return n;
}

bool write_obj(const fs::path& path, const Package& pkg, const Model& m) {
    std::ofstream out(path, std::ios::trunc);
    out << "# " << m.name << " (exported by Lapifors; game data, do not commit)\n";
    // One vertex per section vertex, numbered in section order.
    std::vector<std::size_t> base(m.sections.size());
    std::size_t next = 1;
    for (std::size_t s = 0; s < m.sections.size(); ++s) {
        base[s] = next;
        for (const auto& v : m.sections[s].vertices)
            out << "v " << v.position[0] << ' ' << v.position[2] << ' ' << -v.position[1] << '\n';
        next += m.sections[s].vertices.size();
    }
    for (const auto& sec : m.sections)
        for (const auto& v : sec.vertices) out << "vt " << v.uv[0] << ' ' << -v.uv[1] << '\n';
    for (std::size_t s = 0; s < m.sections.size(); ++s) {
        const auto mat = m.sections[s].material;
        out << "g section" << s << "\nusemtl " << (mat ? pkg.object_path(mat) : std::string("none")) << '\n';
        for (const auto& n : m.nodes) {
            if (n.section != static_cast<std::int32_t>(s) || !drawable(m, n)) continue;
            const std::size_t first = base[s] + static_cast<std::size_t>(n.first_vertex);
            for (int k = 1; k + 1 < n.num_vertices; ++k) {
                std::size_t a = first, b = first + static_cast<std::size_t>(k), c = b + 1;
                out << "f " << a << '/' << a << ' ' << b << '/' << b << ' ' << c << '/' << c << '\n';
            }
        }
    }
    return static_cast<bool>(out);
}

struct LevelInfo {
    std::optional<Level> level;
    std::optional<Model> model;
    std::vector<std::string> problems;
};

LevelInfo load(const Package& pkg) {
    LevelInfo info;
    std::string error;
    info.level = read_level(pkg, error);
    if (!info.level) {
        info.problems.push_back(error);
        return info;
    }
    info.model = read_model(pkg, info.level->model, error);
    if (!info.model) {
        info.problems.push_back("BSP: " + error);
        return info;
    }
    info.problems = validate(*info.model);
    return info;
}

int scan(const fs::path& dir) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (ec) break;
        if (it->is_regular_file() && to_lower(path_to_utf8(it->path().extension())) == ".unr")
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    std::size_t failed = 0, nodes = 0, tris = 0, actors = 0, models = 0, models_failed = 0;
    for (const auto& f : files) {
        std::string error;
        std::string rel = path_to_utf8(fs::relative(f, dir, ec));
        auto pkg = Package::open(f, error);
        if (!pkg) {
            std::printf("FAIL  %s: %s\n", rel.c_str(), error.c_str());
            ++failed;
            continue;
        }
        auto info = load(*pkg);
        if (!info.problems.empty()) {
            std::printf("FAIL  %s: %s\n", rel.c_str(), info.problems[0].c_str());
            ++failed;
            continue;
        }
        nodes += info.model->nodes.size();
        tris += triangle_count(*info.model);
        actors += static_cast<std::size_t>(
            std::count_if(info.level->actors.begin(), info.level->actors.end(), [](ObjectRef a) { return a != 0; }));
        // Every other Model in the map (brushes, movers, volumes).
        for (std::size_t i = 0; i < pkg->exports().size(); ++i) {
            if (pkg->export_class(pkg->exports()[i]) != "Model") continue;
            ++models;
            auto m = read_model(*pkg, static_cast<ObjectRef>(i + 1), error);
            std::vector<std::string> problems = m ? validate(*m) : std::vector<std::string>{error};
            if (!problems.empty()) {
                if (models_failed++ < 10)
                    std::printf("FAIL  %s: %s: %s\n", rel.c_str(), pkg->object_path(static_cast<ObjectRef>(i + 1)).c_str(),
                                problems[0].c_str());
            }
        }
    }
    std::printf("maps:      %zu read and consistent, %zu failed\n", files.size() - failed, failed);
    std::printf("models:    %zu read and consistent, %zu failed\n", models - models_failed, models_failed);
    std::printf("level BSP: %zu nodes, %zu visible triangles, %zu actors\n", nodes, tris, actors);
    return failed + models_failed == 0 ? 0 : 1;
}

int print_scene(const fs::path& path) {
    std::string error;
    auto s = scene::build_level_scene(path, error);
    if (!s) {
        std::fprintf(stderr, "lapifors level: %s: %s\n", path_to_utf8(path).c_str(), error.c_str());
        return 1;
    }
    std::size_t texels = 0;
    for (const auto& t : s->textures) texels += t.image.rgba.size() / 4;
    std::printf("BSP:       %zu triangles\n", s->stats.bsp_triangles);
    std::printf("meshes:    %zu static mesh actors, %zu triangles drawn\n", s->stats.static_mesh_actors,
                s->stats.static_mesh_triangles);
    if (s->stats.skinned_sections)
        std::printf("           %zu section(s) drawn with an actor's Skins\n", s->stats.skinned_sections);
    std::printf("terrain:   %zu (%zu triangles over all layers)\n", s->stats.terrains, s->stats.terrain_triangles);
    if (s->stats.terrain_guide_layers)
        std::printf("           %zu layer(s) left out: deco painting guides\n", s->stats.terrain_guide_layers);
    for (const auto& m : s->meshes)
        if (m.name.find(" layer ") != std::string::npos)
        {
            // How much of the terrain the layer covers: its mean vertex weight.
            double weight = 0;
            for (const auto& v : m.vertices) weight += v.colour[3];
            if (!m.vertices.empty()) weight /= 255.0 * static_cast<double>(m.vertices.size());
            std::printf("           %s: %s (covers %.0f%%)\n", m.name.c_str(),
                        m.texture >= 0 ? s->textures[static_cast<std::size_t>(m.texture)].name.c_str() : "(no texture)",
                        weight * 100);
        }
    if (!s->stats.blended_bsp.empty()) {
        std::map<std::string, int> counts;
        for (const auto& b : s->stats.blended_bsp) ++counts[b];
        std::printf("BSP blend: %zu section(s) see-through by their surface flags\n", s->stats.blended_bsp.size());
        for (const auto& [name, n] : counts) std::printf("           %s x%d\n", name.c_str(), n);
    }
    std::printf("textures:  %zu (%.1f megatexels)\n", s->textures.size(), static_cast<double>(texels) / 1e6);
    for (const auto& t : s->textures)
        if (t.pan_u != 0 || t.pan_v != 0)
            std::printf("           %s pans %.2f, %.2f textures/s\n", t.name.c_str(), t.pan_u, t.pan_v);
    std::printf("draws:     %zu of %zu meshes\n", s->draws.size(), s->meshes.size());
    std::printf("start:     (%.0f, %.0f, %.0f) facing %.0f degrees\n", s->start[0], s->start[1], s->start[2],
                s->start_yaw * 180.0 / 3.14159265358979);
    std::printf("problems:  %zu materials missing, %zu actors unreadable\n", s->stats.missing_materials,
                s->stats.skipped_actors);
    for (const auto& w : s->warnings) std::printf("    %s\n", w.c_str());
    return 0;
}

}  // namespace

int run_level(std::span<char*> args) {
    std::string file;
    fs::path obj;
    bool scene_info = false;
    std::vector<std::array<float, 6>> traces;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (a == "--scan") {
            if (i + 1 >= args.size()) return usage();
            return scan(path_from_utf8(args[i + 1]));
        } else if (a == "--scene") {
            scene_info = true;
        } else if (a == "--trace" && i + 6 < args.size()) {
            std::array<float, 6> t{};
            for (std::size_t k = 0; k < 6; ++k) t[k] = static_cast<float>(std::atof(args[i + 1 + k]));
            traces.push_back(t);
            i += 6;
        } else if (a == "--obj" && i + 1 < args.size()) {
            obj = path_from_utf8(args[++i]);
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return usage();
        }
    }
    if (file.empty()) return usage();
    if (scene_info) return print_scene(path_from_utf8(file));
    std::string error;
    auto pkg = Package::open(path_from_utf8(file), error);
    if (!pkg) {
        std::fprintf(stderr, "lapifors level: %s: %s\n", file.c_str(), error.c_str());
        return 1;
    }
    auto info = load(*pkg);
    if (!info.level || !info.model) {
        std::fprintf(stderr, "lapifors level: %s: %s\n", file.c_str(), info.problems[0].c_str());
        return 1;
    }
    const auto& l = *info.level;
    const auto& m = *info.model;
    std::printf("map:       %s (saved as %s)\n", file.c_str(), l.url_map.c_str());
    std::printf("actors:    %zu\n",
                static_cast<std::size_t>(std::count_if(l.actors.begin(), l.actors.end(), [](ObjectRef a) { return a != 0; })));
    std::map<std::string, std::size_t> classes;
    for (ObjectRef a : l.actors)
        if (a > 0) ++classes[pkg->export_class(pkg->exports()[static_cast<std::size_t>(a - 1)])];
    std::vector<std::pair<std::size_t, std::string>> top;
    for (const auto& [c, n] : classes) top.emplace_back(n, c);
    std::sort(top.rbegin(), top.rend());
    for (std::size_t i = 0; i < top.size() && i < 8; ++i) std::printf("    %5zu  %s\n", top[i].first, top[i].second.c_str());
    std::printf("BSP:       %s: %zu nodes, %zu surfaces, %zu points, %zu sections, %zu zones, %zu leaves\n",
                m.name.c_str(), m.nodes.size(), m.surfs.size(), m.points.size(), m.sections.size(), m.zones.size(),
                m.leaves.size());
    std::printf("visible:   %zu triangles\n", triangle_count(m));
    std::printf("bounds:    (%.0f, %.0f, %.0f) to (%.0f, %.0f, %.0f)\n", m.bounds[0], m.bounds[1], m.bounds[2], m.bounds[3],
                m.bounds[4], m.bounds[5]);
    for (const auto& p : info.problems) std::printf("problem:   %s\n", p.c_str());
    for (const auto& t : traces) {
        const Vec3 from{t[0], t[1], t[2]}, to{t[3], t[4], t[5]};
        auto hit = bsp_line_trace(m, from, to);
        if (hit) {
            std::printf("trace:     hit at (%.1f, %.1f, %.1f), time %.3f, normal (%.2f, %.2f, %.2f)\n", hit->location[0],
                        hit->location[1], hit->location[2], hit->time, hit->normal[0], hit->normal[1], hit->normal[2]);
            if (hit->node >= 0 && static_cast<std::size_t>(hit->node) < m.nodes.size()) {
                const auto& nd = m.nodes[static_cast<std::size_t>(hit->node)];
                if (nd.surf >= 0 && static_cast<std::size_t>(nd.surf) < m.surfs.size()) {
                    const auto& sf = m.surfs[static_cast<std::size_t>(nd.surf)];
                    std::printf("           surface %d: %s, poly flags 0x%08x\n", nd.surf,
                                sf.material ? pkg->object_path(sf.material).c_str() : "no material", sf.poly_flags);
                }
            }
        } else {
            std::printf("trace:     clear\n");
        }
    }
    if (!obj.empty()) {
        if (is_inside_lapifors_repo(obj)) {
            std::fprintf(stderr, "lapifors level: refusing to write game geometry inside the Lapifors source folder\n");
            return 1;
        }
        if (!write_obj(obj, *pkg, m)) {
            std::fprintf(stderr, "lapifors level: cannot write %s\n", path_to_utf8(obj).c_str());
            return 1;
        }
    }
    return info.problems.empty() ? 0 : 1;
}

}  // namespace lapifors
