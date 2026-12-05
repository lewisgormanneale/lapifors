#include "unreal/static_mesh.h"

#include <algorithm>
#include <cstring>

#include "unreal/archive.h"
#include "unreal/properties.h"

namespace lapifors::unreal {

namespace {

constexpr std::int32_t kMaxElements = 1 << 22;

std::int32_t count(Archive& ar, std::size_t element_size) {
    std::int32_t n = ar.compact_index();
    if (n < 0 || n > kMaxElements ||
        std::uint64_t(n) * element_size > ar.size() - std::min<std::uint64_t>(ar.size(), ar.tell()))
        return -1;
    return n;
}

void floats(Archive& ar, float* out, int n) {
    for (int i = 0; i < n; ++i) {
        std::uint32_t bits = ar.u32();
        std::memcpy(&out[i], &bits, 4);
    }
}

}  // namespace

std::optional<StaticMesh> read_static_mesh(const Package& pkg, ObjectRef ref, std::string& error) {
    if (ref <= 0 || static_cast<std::size_t>(ref) > pkg.exports().size()) {
        error = "not an export of this package";
        return std::nullopt;
    }
    const auto& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
    if (pkg.export_class(e) != "StaticMesh") {
        error = "object is a " + pkg.export_class(e) + ", not a StaticMesh";
        return std::nullopt;
    }
    std::vector<std::uint8_t> bytes;
    if (!pkg.read_export_data(e, bytes)) {
        error = "cannot read object data";
        return std::nullopt;
    }
    auto start = skip_object_header(e, bytes);
    if (!start) {
        error = "bad object header";
        return std::nullopt;
    }
    auto props = read_properties(pkg, bytes, *start, error);
    if (!props) return std::nullopt;

    StaticMesh mesh;
    mesh.name = pkg.object_path(ref);
    for (const auto& m : props->struct_array(pkg, "Materials")) mesh.materials.push_back(m.get_object("Material"));

    MemoryByteSource src(bytes);
    Archive ar(src);
    ar.seek(props->end());

    // UPrimitive: bounding box and sphere.
    floats(ar, mesh.bounds.data(), 6);
    ar.u8();  // IsValid
    floats(ar, mesh.sphere.data(), 4);

    std::int32_t n = count(ar, 14);
    if (n < 0) {
        error = "bad section count";
        return std::nullopt;
    }
    for (std::int32_t i = 0; i < n; ++i) {
        StaticMeshSection s;
        s.is_strip = ar.u32() != 0;
        s.first_index = ar.u16();
        s.min_vertex = ar.u16();
        s.max_vertex = ar.u16();
        s.num_triangles = ar.u16();
        s.num_primitives = ar.u16();
        mesh.sections.push_back(s);
    }

    float box[6];
    floats(ar, box, 6);  // the mesh's own bounding box
    ar.u8();

    n = count(ar, 24);
    if (n < 0) {
        error = "bad vertex count";
        return std::nullopt;
    }
    mesh.vertices.resize(static_cast<std::size_t>(n));
    for (auto& v : mesh.vertices) {
        floats(ar, v.position.data(), 3);
        floats(ar, v.normal.data(), 3);
    }
    ar.u32();  // revision

    // Colour stream, then alpha stream (FColor is stored B, G, R, A).
    for (int stream = 0; stream < 2; ++stream) {
        n = count(ar, 4);
        if (n < 0) {
            error = "bad colour stream";
            return std::nullopt;
        }
        std::vector<std::array<std::uint8_t, 4>> c(static_cast<std::size_t>(n));
        for (auto& px : c) {
            std::uint8_t b = ar.u8(), g = ar.u8(), r = ar.u8(), a = ar.u8();
            px = {r, g, b, a};
        }
        ar.u32();  // revision
        if (stream == 0) {
            mesh.colours = std::move(c);
        } else if (c.size() == mesh.colours.size()) {
            for (std::size_t i = 0; i < c.size(); ++i) mesh.colours[i][3] = c[i][3];
        }
    }

    n = count(ar, 1);
    if (n < 0 || n > 8) {
        error = "bad UV stream count";
        return std::nullopt;
    }
    for (std::int32_t s = 0; s < n; ++s) {
        std::int32_t uvs = count(ar, 8);
        if (uvs < 0) {
            error = "bad UV stream";
            return std::nullopt;
        }
        std::vector<std::array<float, 2>> set(static_cast<std::size_t>(uvs));
        for (auto& uv : set) floats(ar, uv.data(), 2);
        ar.u32();  // coordinate index
        ar.u32();  // revision
        mesh.uv_sets.push_back(std::move(set));
    }

    n = count(ar, 2);
    if (n < 0) {
        error = "bad index count";
        return std::nullopt;
    }
    mesh.indices.resize(static_cast<std::size_t>(n));
    for (auto& i : mesh.indices) i = ar.u16();
    ar.u32();  // revision
    // The rest (wireframe indices, collision model, kDOP tree, raw triangles) is
    // not needed for drawing and is read later when collision is implemented.

    if (!ar.ok()) {
        error = "truncated static mesh";
        return std::nullopt;
    }
    for (auto i : mesh.indices) {
        if (i >= mesh.vertices.size()) {
            error = "index out of range";
            return std::nullopt;
        }
    }
    for (const auto& s : mesh.sections) {
        std::size_t needed = s.is_strip ? std::size_t(s.first_index) + s.num_primitives + 2
                                        : std::size_t(s.first_index) + std::size_t(s.num_primitives) * 3;
        if (s.num_primitives > 0 && needed > mesh.indices.size()) {
            error = "section runs past the index buffer";
            return std::nullopt;
        }
    }
    return mesh;
}

}  // namespace lapifors::unreal
