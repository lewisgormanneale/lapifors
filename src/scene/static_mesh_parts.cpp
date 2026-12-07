#include "scene/static_mesh_parts.h"

#include <algorithm>
#include <cmath>

#include "unreal/static_mesh.h"

namespace lapifors::scene {

namespace {

// The same fixed light as the level's static meshes until lightmaps are read.
std::uint8_t shade(const std::array<float, 3>& n) {
    const float light[3] = {0.32f, 0.45f, 0.83f};
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    const float d = len > 0 ? (n[0] * light[0] + n[1] * light[1] + n[2] * light[2]) / len : 0;
    return static_cast<std::uint8_t>(std::clamp(0.6f + 0.4f * std::max(d, -0.25f), 0.0f, 1.0f) * 255.0f);
}

}  // namespace

std::optional<std::vector<StaticMeshPart>> build_static_mesh_parts(unreal::PackageSet& set, unreal::ObjectHandle h,
                                                                   std::string& error) {
    if (!h) {
        error = "no mesh";
        return std::nullopt;
    }
    auto m = unreal::read_static_mesh(*h.pkg, h.ref, error);
    if (!m) return std::nullopt;
    const bool uvs = !m->uv_sets.empty() && m->uv_sets[0].size() == m->vertices.size();
    std::vector<render::Vertex> verts(m->vertices.size());
    for (std::size_t i = 0; i < verts.size(); ++i) {
        auto& out = verts[i];
        for (std::size_t a = 0; a < 3; ++a) out.position[a] = m->vertices[i].position[a];
        if (uvs) {
            out.uv[0] = m->uv_sets[0][i][0];
            out.uv[1] = m->uv_sets[0][i][1];
        }
        out.colour[0] = out.colour[1] = out.colour[2] = shade(m->vertices[i].normal);
        out.colour[3] = 255;
    }
    std::vector<StaticMeshPart> parts;
    for (std::size_t s = 0; s < m->sections.size(); ++s) {
        const auto& sec = m->sections[s];
        StaticMeshPart part;
        part.vertices = verts;
        for (std::size_t t = 0; t < sec.num_primitives; ++t) {
            const std::size_t i0 = sec.is_strip ? sec.first_index + t : sec.first_index + t * 3;
            if (i0 + 2 >= m->indices.size()) break;
            std::uint32_t a = m->indices[i0], b = m->indices[i0 + 1], c = m->indices[i0 + 2];
            if (sec.is_strip && (t % 2)) std::swap(b, c);
            if (a >= verts.size() || b >= verts.size() || c >= verts.size()) continue;
            part.indices.insert(part.indices.end(), {a, b, c});
        }
        if (part.indices.empty()) continue;
        if (s < m->materials.size() && m->materials[s]) part.material = set.resolve(*h.pkg, m->materials[s]);
        parts.push_back(std::move(part));
    }
    return parts;
}

}  // namespace lapifors::scene
