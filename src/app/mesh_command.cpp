// `lapifors mesh` and `lapifors anim`: list, check and export static meshes,
// skeletal meshes and their animations.

#include "app/commands.h"

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/package.h"
#include "unreal/pose.h"
#include "unreal/skeletal.h"
#include "unreal/static_mesh.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using namespace unreal;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors mesh <package> [--obj DIR] [--name NAME] [--pose SEQUENCE[@FRAME]]\n"
                 "       lapifors mesh --scan <folder>\n"
                 "\n"
                 "Lists the static and skeletal meshes in a package. --obj writes each one (or\n"
                 "just NAME) as a Wavefront .obj file. Skeletal meshes are written in their\n"
                 "reference pose, or with --pose in a frame of one of their animations.\n"
                 "--scan reads every mesh and animation under a folder and checks them.\n");
    return 1;
}

std::vector<ObjectRef> refs_of_class(const Package& pkg, std::string_view class_name) {
    std::vector<ObjectRef> refs;
    for (std::size_t i = 0; i < pkg.exports().size(); ++i) {
        if (pkg.export_class(pkg.exports()[i]) == class_name) refs.push_back(static_cast<ObjectRef>(i + 1));
    }
    return refs;
}

std::vector<ObjectRef> mesh_refs(const Package& pkg) { return refs_of_class(pkg, "StaticMesh"); }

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

bool write_skeletal_obj(const fs::path& path, const Package& pkg, const SkeletalMesh& m,
                        const std::vector<Vec3>& points) {
    std::ofstream out(path, std::ios::trunc);
    out << "# " << m.name << " (exported by Lapifors; game data, do not commit)\n";
    for (const auto& w : m.wedges) {
        const auto& p = points[w.point];
        out << "v " << p[0] << ' ' << p[2] << ' ' << -p[1] << '\n';
    }
    for (const auto& w : m.wedges) out << "vt " << w.uv[0] << ' ' << 1.0f - w.uv[1] << '\n';
    for (std::size_t mat = 0; mat < m.materials.size(); ++mat) {
        bool any = false;
        for (const auto& t : m.triangles) {
            if (t.material != mat) continue;
            if (!any) {
                const auto tex = m.materials[mat].texture;
                std::string name = tex >= 0 && static_cast<std::size_t>(tex) < m.textures.size() && m.textures[tex]
                                       ? pkg.object_path(m.textures[tex])
                                       : "none";
                out << "g material" << mat << "\nusemtl " << name << '\n';
                any = true;
            }
            out << 'f';
            for (int k = 0; k < 3; ++k) out << ' ' << t.wedges[k] + 1 << '/' << t.wedges[k] + 1;
            out << '\n';
        }
    }
    return static_cast<bool>(out);
}

// The mesh's points posed at a frame of a sequence of its default animation.
std::optional<std::vector<Vec3>> posed_points(const Package& pkg, const SkeletalMesh& mesh, std::string_view pose,
                                              std::string& error) {
    std::string seq_name(pose);
    float frame = 0;
    if (auto at = pose.find('@'); at != std::string_view::npos) {
        seq_name = std::string(pose.substr(0, at));
        frame = std::strtof(std::string(pose.substr(at + 1)).c_str(), nullptr);
    }
    if (!mesh.animation) {
        error = "the mesh has no default animation";
        return std::nullopt;
    }
    ObjectRef anim_ref = mesh.animation;
    if (anim_ref < 0) anim_ref = pkg.find_export(pkg.object_name(anim_ref), "MeshAnimation");
    if (anim_ref <= 0) {
        error = "the animation " + pkg.object_path(mesh.animation) + " is in another package";
        return std::nullopt;
    }
    auto anim = read_mesh_animation(pkg, anim_ref, error);
    if (!anim) return std::nullopt;
    for (std::size_t i = 0; i < anim->sequences.size(); ++i) {
        if (!iequals(anim->sequences[i].name, seq_name)) continue;
        auto bones = animated_pose(mesh, *anim, i, frame, error);
        if (!bones) return std::nullopt;
        return skin(mesh, *bones);
    }
    error = "no sequence named " + seq_name + " in " + anim->name;
    return std::nullopt;
}

int scan(const fs::path& dir) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (ec) break;
        std::string ext = to_lower(path_to_utf8(it->path().extension()));
        if (it->is_regular_file() && (ext == ".usx" || ext == ".unr" || ext == ".u" || ext == ".ukx"))
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    std::size_t total = 0, failed = 0, outside = 0, vertices = 0, triangles = 0;
    std::size_t skel_total = 0, skel_failed = 0, anim_total = 0, anim_failed = 0, sequences = 0, bones = 0;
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
        for (ObjectRef ref : refs_of_class(*pkg, "SkeletalMesh")) {
            ++skel_total;
            auto mesh = read_skeletal_mesh(*pkg, ref, error);
            std::vector<std::string> problems;
            if (!mesh) problems.push_back(error);
            else problems = validate(*mesh);
            if (!problems.empty()) {
                if (skel_failed++ < 10)
                    std::printf("FAIL  %s: %s: %s\n", path_to_utf8(fs::relative(f, dir, ec)).c_str(),
                                pkg->object_path(ref).c_str(), problems[0].c_str());
                continue;
            }
            bones += mesh->bones.size();
        }
        for (ObjectRef ref : refs_of_class(*pkg, "MeshAnimation")) {
            ++anim_total;
            auto anim = read_mesh_animation(*pkg, ref, error);
            std::vector<std::string> problems;
            if (!anim) problems.push_back(error);
            else problems = validate(*anim);
            if (!problems.empty()) {
                if (anim_failed++ < 10)
                    std::printf("FAIL  %s: %s: %s\n", path_to_utf8(fs::relative(f, dir, ec)).c_str(),
                                pkg->object_path(ref).c_str(), problems[0].c_str());
                continue;
            }
            sequences += anim->sequences.size();
        }
    }
    std::printf("meshes:    %zu read, %zu failed\n", total - failed, failed);
    std::printf("geometry:  %zu vertices, %zu triangles\n", vertices, triangles);
    std::printf("bounds:    %zu of %zu meshes have every vertex inside their bounding box\n",
                total - failed - outside, total - failed);
    std::printf("skeletal:  %zu read and consistent, %zu failed (%zu bones)\n", skel_total - skel_failed, skel_failed,
                bones);
    std::printf("animation: %zu read and consistent, %zu failed (%zu sequences)\n", anim_total - anim_failed,
                anim_failed, sequences);
    return failed + skel_failed + anim_failed == 0 ? 0 : 1;
}

}  // namespace

int run_mesh(std::span<char*> args) {
    std::string file, only, pose;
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
        } else if (a == "--pose" && i + 1 < args.size()) {
            pose = args[++i];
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
    for (ObjectRef ref : refs_of_class(*pkg, "SkeletalMesh")) {
        std::string name = pkg->object_path(ref);
        if (!only.empty() && !iequals(name, only) && !iequals(pkg->object_name(ref), only)) continue;
        ++matched;
        auto mesh = read_skeletal_mesh(*pkg, ref, error);
        if (!mesh) {
            std::printf("%-48s error: %s\n", name.c_str(), error.c_str());
            ++failures;
            continue;
        }
        std::printf("%-48s %5zu verts %5zu tris %3zu bones (skeletal", name.c_str(), mesh->points.size(),
                    mesh->triangles.size(), mesh->bones.size());
        if (mesh->animation) std::printf(", animation %s", pkg->object_path(mesh->animation).c_str());
        std::printf(")\n");
        std::printf("    bounds (%.1f %.1f %.1f)..(%.1f %.1f %.1f), origin (%.1f %.1f %.1f), rotation origin (%d %d %d), scale (%.2f %.2f %.2f)\n",
                    mesh->bounds[0], mesh->bounds[1], mesh->bounds[2], mesh->bounds[3], mesh->bounds[4], mesh->bounds[5],
                    mesh->origin[0], mesh->origin[1], mesh->origin[2], mesh->rotation_origin[0], mesh->rotation_origin[1],
                    mesh->rotation_origin[2], mesh->scale[0], mesh->scale[1], mesh->scale[2]);
        for (const auto& p : validate(*mesh)) std::printf("    problem: %s\n", p.c_str());
        for (std::size_t s = 0; s < mesh->textures.size(); ++s) {
            if (mesh->textures[s]) std::printf("    skin %zu: %s\n", s, pkg->object_path(mesh->textures[s]).c_str());
        }
        if (out_dir.empty()) continue;
        std::vector<Vec3> points = mesh->points;
        if (!pose.empty()) {
            auto posed = posed_points(*pkg, *mesh, pose, error);
            if (!posed) {
                std::printf("  cannot pose: %s\n", error.c_str());
                ++failures;
                continue;
            }
            points = std::move(*posed);
        }
        if (!write_skeletal_obj(out_dir / file_name_for(name), *pkg, *mesh, points)) {
            std::printf("  could not write .obj\n");
            ++failures;
        }
    }
    if (!only.empty() && matched == 0) {
        std::fprintf(stderr, "lapifors mesh: no mesh named %s\n", only.c_str());
        return 1;
    }
    return failures == 0 ? 0 : 1;
}

static int anim_usage() {
    std::fprintf(stderr,
                 "usage: lapifors anim <package> [--name NAME]\n"
                 "\n"
                 "Lists the animation sets in a package (.ukx) and their sequences.\n");
    return 1;
}

int run_anim(std::span<char*> args) {
    std::string file, only;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (a == "--name" && i + 1 < args.size()) {
            only = args[++i];
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return anim_usage();
        }
    }
    if (file.empty()) return anim_usage();
    std::string error;
    auto pkg = Package::open(path_from_utf8(file), error);
    if (!pkg) {
        std::fprintf(stderr, "lapifors anim: %s: %s\n", file.c_str(), error.c_str());
        return 1;
    }
    int failures = 0, matched = 0;
    for (ObjectRef ref : refs_of_class(*pkg, "MeshAnimation")) {
        std::string name = pkg->object_path(ref);
        if (!only.empty() && !iequals(name, only) && !iequals(pkg->object_name(ref), only)) continue;
        ++matched;
        auto anim = read_mesh_animation(*pkg, ref, error);
        if (!anim) {
            std::printf("%s: error: %s\n", name.c_str(), error.c_str());
            ++failures;
            continue;
        }
        std::printf("%s: %zu bones, %zu sequences\n", name.c_str(), anim->bones.size(), anim->sequences.size());
        for (const auto& p : validate(*anim)) std::printf("    problem: %s\n", p.c_str());
        for (const auto& s : anim->sequences) {
            std::printf("    %-32s %4d frames at %4.1f fps (%5.2f s)", s.name.c_str(), s.num_frames, s.rate,
                        s.rate > 0 ? s.num_frames / s.rate : 0.0);
            if (!s.groups.empty()) {
                std::printf("  groups:");
                for (const auto& g : s.groups) std::printf(" %s", g.c_str());
            }
            for (const auto& n : s.notifies) std::printf("  @%.2f %s", n.time, n.function.c_str());
            std::printf("\n");
        }
    }
    if (!only.empty() && matched == 0) {
        std::fprintf(stderr, "lapifors anim: no animation named %s\n", only.c_str());
        return 1;
    }
    return failures == 0 ? 0 : 1;
}

}  // namespace lapifors
