#include "scene/level_scene.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>

#include "platform/text.h"
#include "unreal/model.h"
#include "unreal/package_set.h"
#include "unreal/properties.h"
#include "unreal/static_mesh.h"

namespace lapifors::scene {

namespace {

using namespace unreal;
using V3 = std::array<float, 3>;

constexpr std::size_t kMaxWarnings = 20;
constexpr float kRotatorToRadians = 2.0f * std::numbers::pi_v<float> / 65536.0f;
constexpr std::uint8_t kDrawTypeStaticMesh = 8;

// Simple fixed lighting until lightmaps are read: a soft key light from above.
std::uint8_t shade(const V3& normal) {
    const V3 light{0.32f, 0.45f, 0.83f};
    float len = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    float d = len > 0 ? (normal[0] * light[0] + normal[1] * light[1] + normal[2] * light[2]) / len : 0;
    float s = 0.6f + 0.4f * std::max(d, -0.25f);
    return static_cast<std::uint8_t>(std::clamp(s, 0.0f, 1.0f) * 255.0f);
}

class Builder {
public:
    Builder(Scene& scene, PackageSet& set) : scene_(scene), set_(set) {}

    void warn(std::string message) {
        if (scene_.warnings.size() < kMaxWarnings) scene_.warnings.push_back(std::move(message));
    }

    // Scene texture index and blend for a material reference, cached.
    std::pair<int, BlendMode> material(const Package& pkg, ObjectRef ref) {
        if (!ref) return {-1, BlendMode::Opaque};
        ObjectHandle key = set_.resolve(pkg, ref);
        if (auto it = materials_.find(key); key && it != materials_.end()) return it->second;
        std::pair<int, BlendMode> result{-1, BlendMode::Opaque};
        std::string error;
        auto m = resolve_material(set_, pkg, ref, error);
        if (m) {
            result.second = m->blend;
            if (auto it = textures_.find(m->texture); it != textures_.end()) {
                result.first = it->second;
            } else if (auto img = load_texture(set_, m->texture, error)) {
                if (m->blend == BlendMode::Opaque || m->blend == BlendMode::Modulated)
                    for (std::size_t i = 3; i < img->rgba.size(); i += 4) img->rgba[i] = 255;
                scene_.textures.push_back({m->texture.pkg->object_path(m->texture.ref), std::move(*img)});
                result.first = static_cast<int>(scene_.textures.size() - 1);
                textures_[m->texture] = result.first;
            } else {
                m.reset();
            }
        }
        if (!m) {
            ++scene_.stats.missing_materials;
            warn("material " + pkg.object_path(ref) + ": " + error);
        }
        if (key) materials_[key] = result;
        return result;
    }

    void add_bsp(const Package& pkg, const Model& model) {
        for (std::size_t s = 0; s < model.sections.size(); ++s) {
            const auto& sec = model.sections[s];
            SceneMesh mesh;
            mesh.name = "BSP section " + std::to_string(s);
            for (const auto& v : sec.vertices) {
                render::Vertex out{};
                for (int i = 0; i < 3; ++i) out.position[i] = v.position[i];
                out.uv[0] = v.uv[0];
                out.uv[1] = v.uv[1];
                const std::uint8_t l = shade(v.normal);
                out.colour[0] = out.colour[1] = out.colour[2] = l;
                out.colour[3] = 255;
                mesh.vertices.push_back(out);
            }
            for (const auto& n : model.nodes) {
                if (n.section != static_cast<std::int32_t>(s) || !drawable(model, n)) continue;
                const auto first = static_cast<std::uint32_t>(n.first_vertex);
                if (first + n.num_vertices > mesh.vertices.size()) continue;
                for (std::uint32_t k = 1; k + 1 < n.num_vertices; ++k) {
                    mesh.indices.insert(mesh.indices.end(), {first, first + k, first + k + 1});
                    ++scene_.stats.bsp_triangles;
                }
            }
            if (mesh.indices.empty()) continue;
            std::tie(mesh.texture, mesh.blend) = material(pkg, sec.material);
            scene_.meshes.push_back(std::move(mesh));
            scene_.draws.push_back({scene_.meshes.size() - 1, render::Mat4{}});
        }
    }

    // The scene meshes (one per section) for a static mesh, cached.
    const std::vector<std::size_t>* static_mesh(const Package& pkg, ObjectRef ref) {
        ObjectHandle h = set_.resolve(pkg, ref);
        if (!h) {
            warn("static mesh " + pkg.object_path(ref) + " not found");
            return nullptr;
        }
        if (auto it = static_meshes_.find(h); it != static_meshes_.end()) return &it->second;
        auto& sections = static_meshes_[h];
        std::string error;
        auto m = read_static_mesh(*h.pkg, h.ref, error);
        if (!m) {
            warn("static mesh " + h.pkg->object_path(h.ref) + ": " + error);
            return &sections;
        }
        const bool uvs = !m->uv_sets.empty() && m->uv_sets[0].size() == m->vertices.size();
        std::vector<render::Vertex> verts(m->vertices.size());
        for (std::size_t i = 0; i < verts.size(); ++i) {
            auto& out = verts[i];
            for (int a = 0; a < 3; ++a) out.position[a] = m->vertices[i].position[a];
            if (uvs) {
                out.uv[0] = m->uv_sets[0][i][0];
                out.uv[1] = m->uv_sets[0][i][1];
            }
            const std::uint8_t l = shade(m->vertices[i].normal);
            out.colour[0] = out.colour[1] = out.colour[2] = l;
            out.colour[3] = 255;
        }
        for (std::size_t s = 0; s < m->sections.size(); ++s) {
            const auto& sec = m->sections[s];
            SceneMesh mesh;
            mesh.name = h.pkg->object_path(h.ref) + " section " + std::to_string(s);
            mesh.vertices = verts;
            for (std::size_t t = 0; t < sec.num_primitives; ++t) {
                std::size_t i0 = sec.is_strip ? sec.first_index + t : sec.first_index + t * 3;
                if (i0 + 2 >= m->indices.size()) break;
                std::uint32_t a = m->indices[i0], b = m->indices[i0 + 1], c = m->indices[i0 + 2];
                if (sec.is_strip && (t % 2)) std::swap(b, c);
                if (a >= verts.size() || b >= verts.size() || c >= verts.size()) continue;
                mesh.indices.insert(mesh.indices.end(), {a, b, c});
            }
            if (mesh.indices.empty()) continue;
            const ObjectRef mat = s < m->materials.size() ? m->materials[s] : 0;
            std::tie(mesh.texture, mesh.blend) = material(*h.pkg, mat);
            scene_.meshes.push_back(std::move(mesh));
            sections.push_back(scene_.meshes.size() - 1);
        }
        return &sections;
    }

    void add_actor(const Package& pkg, ObjectRef ref) {
        const ExportEntry& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
        const std::string cls = pkg.export_class(e);
        std::vector<std::uint8_t> bytes;
        if (!pkg.read_export_data(e, bytes)) return;
        auto start = skip_object_header(e, bytes);
        std::string error;
        std::optional<PropertyList> props;
        if (start) props = read_properties(pkg, bytes, *start, error);
        if (!props) {
            ++scene_.stats.skipped_actors;
            warn("actor " + pkg.object_path(ref) + ": " + error);
            return;
        }
        const V3 location = props->get_vector("Location");
        const auto rot = props->get_rotator("Rotation");
        if (lower_contains(cls, "playerstart") && !found_start_) {
            found_start_ = true;
            scene_.start = location;
            scene_.start_yaw = static_cast<float>(rot[1]) * kRotatorToRadians;
        }
        const ObjectRef mesh_ref = props->get_object("StaticMesh");
        if (!mesh_ref) return;
        const bool is_static_mesh_actor = iequals(cls, "StaticMeshActor") || iequals(cls, "MeshDecal");
        const std::uint8_t draw_type = props->get_byte("DrawType", is_static_mesh_actor ? kDrawTypeStaticMesh : 0);
        if (draw_type != kDrawTypeStaticMesh) return;
        if (props->get_bool("bHidden")) return;
        const auto* sections = static_mesh(pkg, mesh_ref);
        if (!sections || sections->empty()) return;
        const float scale = props->get_float("DrawScale", 1.0f);
        V3 scale3 = props->get_vector("DrawScale3D", {1, 1, 1});
        for (auto& v : scale3) v *= scale;
        const V3 rotation{rot[0] * kRotatorToRadians, rot[1] * kRotatorToRadians, rot[2] * kRotatorToRadians};
        const render::Mat4 t = render::unreal_transform(location, rotation, scale3);
        ++scene_.stats.static_mesh_actors;
        for (std::size_t m : *sections) {
            scene_.draws.push_back({m, t});
            scene_.stats.static_mesh_triangles += scene_.meshes[m].indices.size() / 3;
        }
    }

private:
    static bool lower_contains(const std::string& s, std::string_view part) {
        return to_lower(s).find(part) != std::string::npos;
    }

    Scene& scene_;
    PackageSet& set_;
    bool found_start_ = false;
    std::map<ObjectHandle, std::pair<int, BlendMode>> materials_;
    std::map<ObjectHandle, int> textures_;
    std::map<ObjectHandle, std::vector<std::size_t>> static_meshes_;
};

}  // namespace

std::optional<Scene> build_level_scene(const std::filesystem::path& path, std::string& error) {
    PackageSet set(data_root_for(path));
    const Package* pkg = set.open(path, error);
    if (!pkg) return std::nullopt;
    auto level = read_level(*pkg, error);
    if (!level) return std::nullopt;
    auto model = read_model(*pkg, level->model, error);
    if (!model) {
        error = "BSP: " + error;
        return std::nullopt;
    }
    Scene scene;
    scene.bounds = model->bounds;
    for (int i = 0; i < 3; ++i) scene.start[i] = (model->bounds[i] + model->bounds[3 + i]) / 2;
    Builder b(scene, set);
    b.add_bsp(*pkg, *model);
    for (ObjectRef a : level->actors)
        if (a > 0 && static_cast<std::size_t>(a) <= pkg->exports().size()) b.add_actor(*pkg, a);
    return scene;
}

}  // namespace lapifors::scene
