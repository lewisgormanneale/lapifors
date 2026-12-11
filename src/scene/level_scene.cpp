#include "scene/level_scene.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <set>

#include "platform/text.h"
#include "unreal/model.h"
#include "unreal/package_set.h"
#include "unreal/properties.h"
#include "unreal/static_mesh.h"
#include "unreal/terrain.h"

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

// UE2 surface poly flags that make an opaque texture see-through.
BlendMode bsp_blend(std::uint32_t flags) {
    if (flags & 0x40) return BlendMode::Modulated;    // PF_Modulated
    if (flags & 0x4) return BlendMode::Translucent;   // PF_Translucent
    if (flags & 0x2) return BlendMode::Masked;        // PF_Masked
    return BlendMode::Opaque;
}

const char* blend_name(BlendMode b) {
    switch (b) {
    case BlendMode::Masked: return "masked";
    case BlendMode::Translucent: return "translucent";
    case BlendMode::Modulated: return "modulated";
    case BlendMode::Alpha: return "alpha";
    default: return "opaque";
    }
}

class Builder {
public:
    Builder(Scene& scene, PackageSet& set) : scene_(scene), set_(set) {}

    void warn(std::string message) {
        if (scene_.warnings.size() < kMaxWarnings) scene_.warnings.push_back(std::move(message));
    }

    // Scene texture index and blend for a material reference, cached.
    // `surface` is how the surface itself asks to be blended, which an
    // opaque material takes on.
    std::pair<int, BlendMode> material(const Package& pkg, ObjectRef ref, BlendMode surface = BlendMode::Opaque) {
        if (!ref) return {-1, BlendMode::Opaque};
        ObjectHandle key = set_.resolve(pkg, ref);
        const std::pair<ObjectHandle, BlendMode> cache_key{key, surface};
        if (auto it = materials_.find(cache_key); key && it != materials_.end()) return it->second;
        std::pair<int, BlendMode> result{-1, BlendMode::Opaque};
        std::string error;
        auto m = resolve_material(set_, pkg, ref, error);
        if (m && m->blend == BlendMode::Opaque) m->blend = surface;
        if (m) {
            result.second = m->blend;
            result.first = texture(*m, error);
            if (result.first < 0) m.reset();
        }
        if (m && m->material_switch && m->switch_count > 1) {
            // A switched surface: its own texture slot, which a running
            // level points at the switch's current material.
            auto [slot, fresh] = switch_slots_.try_emplace(m->material_switch, scene_.material_switches.size());
            if (fresh) {
                MaterialSwitchSlot sw;
                sw.object = m->material_switch;
                sw.path = m->material_switch.pkg->name_of_package() + "." + m->material_switch.pkg->object_path(m->material_switch.ref);
                for (int i = 0; i < m->switch_count; ++i) {
                    std::string e;
                    auto alt = resolve_material(set_, pkg, ref, e, i);
                    sw.textures.push_back(alt ? texture(*alt, e) : -1);
                }
                scene_.material_switches.push_back(std::move(sw));
            }
            switched_textures_[result.first] = static_cast<int>(slot->second);
        }
        if (!m) {
            ++scene_.stats.missing_materials;
            warn("material " + pkg.object_path(ref) + ": " + error);
        }
        if (key) materials_[cache_key] = result;
        return result;
    }

    // The scene texture for a resolved material, loaded once (a switched
    // material's texture is its own, so other surfaces using the same
    // picture do not switch with it).
    int texture(const ResolvedMaterial& m, std::string& error) {
        const bool keep_alpha = !(m.blend == BlendMode::Opaque || m.blend == BlendMode::Modulated);
        const TextureKey tkey{m.texture, m.pan_u, m.pan_v, m.material_switch, keep_alpha, m.opacity};
        if (auto it = textures_.find(tkey); it != textures_.end()) return it->second;
        auto img = load_texture(set_, m, error);
        if (!img) return -1;
        if (m.blend == BlendMode::Opaque || m.blend == BlendMode::Modulated) {
            for (std::size_t i = 3; i < img->rgba.size(); i += 4) img->rgba[i] = 255;
            img->opaque = true;
        }
        scene_.textures.push_back({m.texture.pkg->object_path(m.texture.ref), std::move(*img), m.pan_u, m.pan_v});
        const int index = static_cast<int>(scene_.textures.size() - 1);
        textures_[tkey] = index;
        return index;
    }

    // Which meshes each material switch shows on.
    void finish_switches() {
        for (std::size_t i = 0; i < scene_.meshes.size(); ++i) {
            auto it = switched_textures_.find(scene_.meshes[i].texture);
            if (it != switched_textures_.end()) scene_.material_switches[static_cast<std::size_t>(it->second)].meshes.push_back(i);
        }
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
            // The surface's own poly flags decide how an opaque texture
            // blends (UE2's PF_Translucent, PF_Modulated and PF_Masked: a
            // brush's glass sheets are translucent).
            std::tie(mesh.texture, mesh.blend) = material(pkg, sec.material, bsp_blend(sec.poly_flags));
            if (mesh.blend != BlendMode::Opaque)
                scene_.stats.blended_bsp.push_back((sec.material ? pkg.object_path(sec.material) : std::string("none")) + " (" +
                                                   blend_name(mesh.blend) + ")");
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
            section_slot_[scene_.meshes.size() - 1] = s;
        }
        return &sections;
    }

    // A copy of a static mesh section drawn with another material, cached.
    std::size_t skinned(std::size_t mesh, const Package& pkg, ObjectRef skin) {
        const ObjectHandle h = set_.resolve(pkg, skin);
        if (!h) return mesh;
        const auto key = std::make_pair(mesh, h);
        if (auto it = skinned_.find(key); it != skinned_.end()) return it->second;
        SceneMesh copy = scene_.meshes[mesh];
        std::tie(copy.texture, copy.blend) = material(pkg, skin);
        copy.name += " skin " + pkg.object_path(skin);
        scene_.meshes.push_back(std::move(copy));
        ++scene_.stats.skinned_sections;
        return skinned_[key] = scene_.meshes.size() - 1;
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
        if (props->get_bool("bDeleteMe")) return;
        if (lower_contains(cls, "levelinfo")) level_info_ = ref;
        if (lower_contains(cls, "zoneinfo") || lower_contains(cls, "levelinfo")) read_zone_fog(pkg, ref, *props, bytes);
        // The first sky zone is the one zones link to (ZoneInfo.LinkToSkybox).
        if (lower_contains(cls, "skyzoneinfo")) {
            sky_zones_.insert(ref);
            if (!scene_.sky) scene_.sky = props->get_vector("Location");
        }
        if (iequals(cls, "TerrainInfo")) {
            add_terrain(pkg, ref);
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
        // An actor's Skins replace its static mesh's materials slot by slot,
        // as in UE2 (UStaticMeshInstance/GetSkin): the train's car windows
        // have no material of their own and take theirs from Skins.
        const std::vector<ObjectRef> skins = props->object_array("Skins");
        auto& mine = scene_.actor_draws[pkg.object_name(ref)];
        for (std::size_t m : *sections) {
            const std::size_t slot = section_slot_[m];
            if (slot < skins.size() && skins[slot]) m = skinned(m, pkg, skins[slot]);
            mine.push_back(scene_.draws.size());
            scene_.draws.push_back({m, t});
            scene_.stats.static_mesh_triangles += scene_.meshes[m].indices.size() / 3;
        }
    }

    void read_zone_fog(const Package& pkg, ObjectRef ref, const PropertyList& props, const std::vector<std::uint8_t>& bytes) {
        ZoneFog fog;
        fog.enabled = props.get_bool("bDistanceFog");
        fog.start = props.get_float("DistanceFogStart", fog.start);
        fog.end = props.get_float("DistanceFogEnd", fog.end);
        // Color is B, G, R, A: four bytes, or tagged members in some packages.
        if (const auto* c = props.find("DistanceFogColor")) {
            if (c->size == 4 && c->value_offset + 4 <= bytes.size()) {
                for (int i = 0; i < 3; ++i) fog.colour[static_cast<std::size_t>(i)] = bytes[c->value_offset + 2 - static_cast<std::size_t>(i)] / 255.0f;
            } else if (auto m = props.struct_value(pkg, "DistanceFogColor")) {
                fog.colour = {m->get_byte("R") / 255.0f, m->get_byte("G") / 255.0f, m->get_byte("B") / 255.0f};
            }
        }
        zone_fog_[ref] = fog;
    }

    // Each zone's fog, from the zone actors the BSP names (zone 0, outside
    // every zone actor, takes the LevelInfo's).
    void finish_zones(const Model& model) {
        for (std::size_t i = 0; i < model.zones.size(); ++i) {
            ObjectRef actor = model.zones[i].actor;
            if (!actor) actor = level_info_;
            auto it = zone_fog_.find(actor);
            scene_.zone_fog.push_back(it == zone_fog_.end() ? ZoneFog{} : it->second);
            scene_.zone_is_sky.push_back(actor && sky_zones_.count(actor));
        }
        for (const auto& n : model.nodes) scene_.zone_tree.push_back({n.plane, n.front, n.back, n.zone});
    }

    void add_terrain(const Package& pkg, ObjectRef ref) {
        std::string error;
        auto t = read_terrain(set_, pkg, ref, error);
        if (!t) {
            warn("terrain " + pkg.object_path(ref) + ": " + error);
            ++scene_.stats.skipped_actors;
            return;
        }
        ++scene_.stats.terrains;
        const int w = t->width, h = t->height;
        std::vector<V3> pos(static_cast<std::size_t>(w) * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) pos[static_cast<std::size_t>(y) * w + x] = t->vertex(x, y);
        auto at = [&](int x, int y) { return pos[static_cast<std::size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)]; };
        std::vector<std::uint8_t> light(pos.size());
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const V3 dx = at(x + 1, y), mx = at(x - 1, y), dy = at(x, y + 1), my = at(x, y - 1);
                const V3 a{dx[0] - mx[0], dx[1] - mx[1], dx[2] - mx[2]};
                const V3 b{dy[0] - my[0], dy[1] - my[1], dy[2] - my[2]};
                const V3 n{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
                light[static_cast<std::size_t>(y) * w + x] = shade(n[2] < 0 ? V3{-n[0], -n[1], -n[2]} : n);
            }
        std::vector<std::uint32_t> indices;
        for (int y = 0; y + 1 < h; ++y)
            for (int x = 0; x + 1 < w; ++x) {
                if (!t->quad_visible(x, y)) continue;
                const auto i00 = static_cast<std::uint32_t>(y * w + x), i10 = i00 + 1;
                const auto i01 = i00 + static_cast<std::uint32_t>(w), i11 = i01 + 1;
                if (t->quad_turned(x, y))
                    indices.insert(indices.end(), {i00, i10, i11, i00, i11, i01});
                else
                    indices.insert(indices.end(), {i00, i10, i01, i10, i11, i01});
            }
        if (indices.empty()) return;
        for (std::size_t li = 0; li < t->layers.size(); ++li) {
            const auto& layer = t->layers[li];
            if (li > 0 && layer.alpha_map &&
                std::find(t->deco_density_maps.begin(), t->deco_density_maps.end(), layer.alpha_map) !=
                    t->deco_density_maps.end()) {
                ++scene_.stats.terrain_guide_layers;
                continue;  // the editor's guide for scattering decorations
            }
            // Layer weights from its alpha map, stretched over the heightmap.
            std::optional<RgbaImage> alpha;
            if (li > 0 && layer.alpha_map) {
                std::string aerr;
                alpha = load_texture(set_, set_.resolve(pkg, layer.alpha_map), aerr);
                if (!alpha) warn("terrain alpha map: " + aerr);
            }
            SceneMesh mesh;
            mesh.name = t->name + " layer " + std::to_string(li);
            BlendMode blend;
            std::tie(mesh.texture, blend) = material(pkg, layer.texture);
            mesh.blend = li == 0 ? BlendMode::Opaque : BlendMode::Masked;
            mesh.vertices.resize(pos.size());
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const std::size_t i = static_cast<std::size_t>(y) * w + x;
                    auto& v = mesh.vertices[i];
                    const V3& p = pos[i];
                    for (int k = 0; k < 3; ++k) v.position[k] = p[k];
                    v.uv[0] = layer.u_plane[0] * p[0] + layer.u_plane[1] * p[1] + layer.u_plane[3];
                    v.uv[1] = layer.v_plane[0] * p[0] + layer.v_plane[1] * p[1] + layer.v_plane[3];
                    v.colour[0] = v.colour[1] = v.colour[2] = light[i];
                    v.colour[3] = 255;
                    if (alpha && alpha->width > 0 && alpha->height > 0) {
                        const int ax = std::min(x * alpha->width / w, alpha->width - 1);
                        const int ay = std::min(y * alpha->height / h, alpha->height - 1);
                        v.colour[3] = alpha->rgba[(static_cast<std::size_t>(ay) * alpha->width + ax) * 4 + 3];
                    } else if (li > 0) {
                        v.colour[3] = 0;
                    }
                }
            mesh.indices = indices;
            scene_.stats.terrain_triangles += indices.size() / 3;
            scene_.meshes.push_back(std::move(mesh));
            scene_.draws.push_back({scene_.meshes.size() - 1, render::Mat4{}});
        }
    }

private:
    static bool lower_contains(const std::string& s, std::string_view part) {
        return to_lower(s).find(part) != std::string::npos;
    }

    Scene& scene_;
    PackageSet& set_;
    bool found_start_ = false;
    std::map<ObjectRef, ZoneFog> zone_fog_;
    std::set<ObjectRef> sky_zones_;
    ObjectRef level_info_ = 0;
    std::map<std::pair<ObjectHandle, BlendMode>, std::pair<int, BlendMode>> materials_;
    // A texture, how fast it pans, and the material switch it shows through.
    struct TextureKey {
        ObjectHandle texture;
        float pan_u = 0, pan_v = 0;
        ObjectHandle via_switch;
        bool keep_alpha = false;
        ObjectHandle opacity;
        bool operator<(const TextureKey& o) const {
            if (opacity < o.opacity || o.opacity < opacity) return opacity < o.opacity;
            if (texture < o.texture || o.texture < texture) return texture < o.texture;
            if (pan_u != o.pan_u) return pan_u < o.pan_u;
            if (pan_v != o.pan_v) return pan_v < o.pan_v;
            if (via_switch < o.via_switch || o.via_switch < via_switch) return via_switch < o.via_switch;
            return keep_alpha < o.keep_alpha;
        }
    };
    std::map<TextureKey, int> textures_;
    std::map<ObjectHandle, std::size_t> switch_slots_;
    std::map<int, int> switched_textures_;  // texture index -> material switch
    std::map<ObjectHandle, std::vector<std::size_t>> static_meshes_;
    std::map<std::size_t, std::size_t> section_slot_;  // scene mesh -> its static mesh section (material slot)
    std::map<std::pair<std::size_t, ObjectHandle>, std::size_t> skinned_;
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
    b.finish_zones(*model);
    b.finish_switches();
    return scene;
}

int zone_at(const Scene& scene, const std::array<float, 3>& p) {
    const auto& nodes = scene.zone_tree;
    if (nodes.empty()) return 0;
    std::int32_t node = 0, parent = 0;
    int front = 0;
    for (std::size_t steps = 0; node >= 0 && static_cast<std::size_t>(node) < nodes.size() && steps <= nodes.size(); ++steps) {
        const auto& n = nodes[static_cast<std::size_t>(node)];
        front = n.plane[0] * p[0] + n.plane[1] * p[1] + n.plane[2] * p[2] - n.plane[3] >= 0 ? 1 : 0;
        parent = node;
        node = front ? n.front : n.back;
    }
    return nodes[static_cast<std::size_t>(parent)].zone[static_cast<std::size_t>(front)];
}

const ZoneFog* fog_at(const Scene& scene, const std::array<float, 3>& p) {
    const auto zone = static_cast<std::size_t>(zone_at(scene, p));
    if (zone >= scene.zone_fog.size() || !scene.zone_fog[zone].enabled) return nullptr;
    return &scene.zone_fog[zone];
}

std::optional<std::array<float, 3>> sky_eye(const Scene& scene, const std::array<float, 3>& eye) {
    if (!scene.sky) return std::nullopt;
    const auto zone = static_cast<std::size_t>(zone_at(scene, eye));
    if (zone < scene.zone_is_sky.size() && scene.zone_is_sky[zone]) return std::nullopt;
    return scene.sky;
}

void apply_material_switches(Scene& scene, const std::function<int(std::size_t)>& current) {
    for (std::size_t n = 0; n < scene.material_switches.size(); ++n) {
        const MaterialSwitchSlot& sw = scene.material_switches[n];
        if (sw.textures.empty()) continue;
        const int i = std::clamp(current(n), 0, static_cast<int>(sw.textures.size()) - 1);
        const int tex = sw.textures[static_cast<std::size_t>(i)];
        if (tex < 0) continue;
        for (std::size_t m : sw.meshes)
            if (m < scene.meshes.size()) scene.meshes[m].texture = tex;
    }
}

}  // namespace lapifors::scene
