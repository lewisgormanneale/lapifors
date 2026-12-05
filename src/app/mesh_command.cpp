// `lapifors mesh`: list, check and export static meshes.

#include "app/commands.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/package.h"
#include "unreal/static_mesh.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using namespace unreal;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors mesh <package> [--obj DIR] [--name NAME]\n"
                 "       lapifors mesh --scan <folder>\n"
                 "\n"
                 "Lists the static meshes in a package. --obj writes each one (or just NAME) as a\n"
                 "Wavefront .obj file. --scan reads every static mesh under a folder and checks\n"
                 "that its vertices lie inside its stored bounding box.\n");
    return 1;
}

std::vector<ObjectRef> mesh_refs(const Package& pkg) {
    std::vector<ObjectRef> refs;
    for (std::size_t i = 0; i < pkg.exports().size(); ++i) {
        if (pkg.export_class(pkg.exports()[i]) == "StaticMesh") refs.push_back(static_cast<ObjectRef>(i + 1));
    }
    return refs;
}

std::size_t triangle_count(const StaticMesh& m) {
    std::size_t n = 0;
    for (const auto& s : m.sections) n += s.num_primitives;
    return n;
}

// Largest distance of any vertex outside the stored bounding box.
float outside_bounds(const StaticMesh& m) {
    float worst = 0;
    for (const auto& v : m.vertices) {
        for (int a = 0; a < 3; ++a) {
            worst = std::max(worst, m.bounds[a] - v.position[a]);
            worst = std::max(worst, v.position[a] - m.bounds[3 + a]);
        }
    }
    return worst;
}

std::string file_name_for(std::string_view object_path) {
    std::string out;
    for (char c : object_path) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '-' || c == '_';
        out += ok ? c : '_';
    }
    return out + ".obj";
}

bool write_obj(const fs::path& path, const Package& pkg, const StaticMesh& m) {
    std::ofstream out(path, std::ios::trunc);
    out << "# " << m.name << " (exported by Lapifors; game data, do not commit)\n";
    for (const auto& v : m.vertices) out << "v " << v.position[0] << ' ' << v.position[2] << ' ' << -v.position[1] << '\n';
    for (const auto& v : m.vertices) out << "vn " << v.normal[0] << ' ' << v.normal[2] << ' ' << -v.normal[1] << '\n';
    const bool uvs = !m.uv_sets.empty() && m.uv_sets[0].size() == m.vertices.size();
    if (uvs) {
        for (const auto& uv : m.uv_sets[0]) out << "vt " << uv[0] << ' ' << 1.0f - uv[1] << '\n';
    }
    for (std::size_t s = 0; s < m.sections.size(); ++s) {
        const auto& sec = m.sections[s];
        std::string material = s < m.materials.size() && m.materials[s] ? pkg.object_path(m.materials[s]) : "none";
        out << "g section" << s << "\nusemtl " << material << '\n';
        for (std::size_t t = 0; t < sec.num_primitives; ++t) {
            std::size_t a, b, c;
            if (sec.is_strip) {
                a = m.indices[sec.first_index + t];
                b = m.indices[sec.first_index + t + 1];
                c = m.indices[sec.first_index + t + 2];
                if (t % 2) std::swap(b, c);
            } else {
                a = m.indices[sec.first_index + t * 3];
                b = m.indices[sec.first_index + t * 3 + 1];
                c = m.indices[sec.first_index + t * 3 + 2];
            }
            out << 'f';
            for (std::size_t i : {a, b, c}) {
                out << ' ' << i + 1 << '/';
                if (uvs) out << i + 1;
                out << '/' << i + 1;
            }
            out << '\n';
        }
    }
    return static_cast<bool>(out);
}

int scan(const fs::path& dir) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (ec) break;
        std::string ext = to_lower(path_to_utf8(it->path().extension()));
        if (it->is_regular_file() && (ext == ".usx" || ext == ".unr" || ext == ".u")) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    std::size_t total = 0, failed = 0, outside = 0, vertices = 0, triangles = 0;
    for (const auto& f : files) {
        std::string error;
        auto pkg = Package::open(f, error);
        if (!pkg) continue;
        for (ObjectRef ref : mesh_refs(*pkg)) {
            ++total;
            auto mesh = read_static_mesh(*pkg, ref, error);
            std::string rel = path_to_utf8(fs::relative(f, dir, ec));
            if (!mesh) {
                if (failed++ < 10) std::printf("FAIL  %s: %s: %s\n", rel.c_str(), pkg->object_path(ref).c_str(), error.c_str());
                continue;
            }
            vertices += mesh->vertices.size();
            triangles += triangle_count(*mesh);
            if (float d = outside_bounds(*mesh); d > 1.0f) {
                if (outside++ < 10)
                    std::printf("BOUNDS %s: %s: a vertex lies %.1f units outside the bounding box\n",
                                rel.c_str(), mesh->name.c_str(), d);
            }
        }
    }
    std::printf("meshes:    %zu read, %zu failed\n", total - failed, failed);
    std::printf("geometry:  %zu vertices, %zu triangles\n", vertices, triangles);
    std::printf("bounds:    %zu of %zu meshes have every vertex inside their bounding box\n",
                total - failed - outside, total - failed);
    return failed == 0 ? 0 : 1;
}

}  // namespace

int run_mesh(std::span<char*> args) {
    std::string file, only;
    fs::path out_dir;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (a == "--scan") {
            if (i + 1 >= args.size()) return usage();
            return scan(path_from_utf8(args[i + 1]));
        } else if (a == "--obj" && i + 1 < args.size()) {
            out_dir = path_from_utf8(args[++i]);
        } else if (a == "--name" && i + 1 < args.size()) {
            only = args[++i];
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return usage();
        }
    }
    if (file.empty()) return usage();

    std::string error;
    auto pkg = Package::open(path_from_utf8(file), error);
    if (!pkg) {
        std::fprintf(stderr, "lapifors mesh: %s: %s\n", file.c_str(), error.c_str());
        return 1;
    }
    if (!out_dir.empty()) {
        if (is_inside_lapifors_repo(out_dir)) {
            std::fprintf(stderr,
                         "lapifors mesh: refusing to write game meshes inside the Lapifors source "
                         "folder; choose an --obj folder outside the repository\n");
            return 1;
        }
        std::error_code ec;
        fs::create_directories(out_dir, ec);
    }

    int failures = 0, matched = 0;
    for (ObjectRef ref : mesh_refs(*pkg)) {
        std::string name = pkg->object_path(ref);
        if (!only.empty() && !iequals(name, only) && !iequals(pkg->object_name(ref), only)) continue;
        ++matched;
        auto mesh = read_static_mesh(*pkg, ref, error);
        if (!mesh) {
            std::printf("%-48s error: %s\n", name.c_str(), error.c_str());
            ++failures;
            continue;
        }
        std::printf("%-48s %5zu verts %5zu tris %zu sections\n", name.c_str(), mesh->vertices.size(),
                    triangle_count(*mesh), mesh->sections.size());
        for (std::size_t s = 0; s < mesh->materials.size(); ++s) {
            if (mesh->materials[s]) std::printf("    material %zu: %s\n", s, pkg->object_path(mesh->materials[s]).c_str());
        }
        if (!out_dir.empty() && !write_obj(out_dir / file_name_for(name), *pkg, *mesh)) {
            std::printf("  could not write .obj\n");
            ++failures;
        }
    }
    if (!only.empty() && matched == 0) {
        std::fprintf(stderr, "lapifors mesh: no static mesh named %s\n", only.c_str());
        return 1;
    }
    return failures == 0 ? 0 : 1;
}

}  // namespace lapifors
