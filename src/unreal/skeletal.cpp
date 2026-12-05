#include "unreal/skeletal.h"

#include <cmath>
#include <cstring>
#include <stdexcept>

#include "unreal/archive.h"
#include "unreal/properties.h"

// Layouts follow UE Viewer's notes on Unreal Engine 2 meshes (UnMesh2.h, MIT,
// Konstantin Nosov), checked against every SkeletalMesh and MeshAnimation in the
// game: each object is read to its last byte.

namespace lapifors::unreal {

namespace {

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

constexpr std::int32_t kMaxElements = 1 << 22;

// Reads one object's data, throwing ParseError on anything malformed.
class Reader {
public:
    Reader(const Package& pkg, std::span<const std::uint8_t> data, std::size_t start)
        : pkg_(pkg), src_(data), ar_(src_) {
        ar_.seek(start);
    }

    std::uint64_t tell() const { return ar_.tell(); }
    std::uint64_t size() const { return ar_.size(); }

    std::uint8_t u8() { return check(ar_.u8()); }
    std::uint16_t u16() { return check(ar_.u16()); }
    std::uint32_t u32() { return check(ar_.u32()); }
    std::int32_t i32() { return static_cast<std::int32_t>(u32()); }
    float f32() {
        std::uint32_t bits = u32();
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    Vec3 vec3() { return {f32(), f32(), f32()}; }
    Quat quat() { return {f32(), f32(), f32(), f32()}; }
    std::int32_t index() { return check(ar_.compact_index()); }

    std::string name() {
        std::int32_t n = index();
        if (n < 0 || static_cast<std::size_t>(n) >= pkg_.names().size()) throw ParseError("bad name index");
        return pkg_.name(n);
    }
    ObjectRef object() {
        ObjectRef r = index();
        if (r > 0 && static_cast<std::size_t>(r) > pkg_.exports().size()) throw ParseError("bad object reference");
        if (r < 0 && static_cast<std::size_t>(-r) > pkg_.imports().size()) throw ParseError("bad object reference");
        return r;
    }

    // Element count of an array whose elements take at least min_size bytes each.
    std::size_t count(std::size_t min_size) {
        std::int32_t n = index();
        if (n < 0 || n > kMaxElements || std::uint64_t(n) * min_size > size() - tell())
            throw ParseError("bad array length");
        return static_cast<std::size_t>(n);
    }
    void skip_array(std::size_t element_size) {
        std::size_t n = count(element_size);
        ar_.seek(tell() + n * element_size);
        if (tell() > size()) throw ParseError("truncated");
    }
    // A lazy array starts with the file position just past its data.
    std::uint32_t lazy_header() { return u32(); }

    template <typename T, typename F>
    std::vector<T> array(std::size_t min_size, F&& read) {
        std::vector<T> out(count(min_size));
        for (auto& v : out) v = read();
        return out;
    }

private:
    template <typename T>
    T check(T v) {
        if (!ar_.ok()) throw ParseError("truncated");
        return v;
    }

    const Package& pkg_;
    MemoryByteSource src_;
    Archive ar_;
};

// Reads the object's data and properties; returns where the class data starts.
std::size_t open_object(const Package& pkg, ObjectRef ref, const char* class_name, std::vector<std::uint8_t>& bytes,
                        std::string& name) {
    if (ref <= 0 || static_cast<std::size_t>(ref) > pkg.exports().size()) throw ParseError("not an export of this package");
    const auto& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
    if (pkg.export_class(e) != class_name)
        throw ParseError("object is a " + pkg.export_class(e) + ", not a " + class_name);
    if (!pkg.read_export_data(e, bytes)) throw ParseError("cannot read object data");
    auto start = skip_object_header(e, bytes);
    if (!start) throw ParseError("bad object header");
    std::string error;
    auto props = read_properties(pkg, bytes, *start, error);
    if (!props) throw ParseError(error);
    name = pkg.object_path(ref);
    return props->end();
}

void skip_lod_model(Reader& r) {
    r.skip_array(4);   // skinning data
    r.skip_array(16);  // skin points: position + packed normal
    r.u32();           // soft wedge count
    r.skip_array(18);  // soft sections
    r.skip_array(18);  // rigid sections
    for (int i = 0; i < 2; ++i) {  // soft and rigid index buffers
        r.skip_array(2);
        r.u32();
    }
    r.u32();  // vertex stream: revision and two unknowns, then vertices
    r.u32();
    r.u32();
    r.skip_array(32);
    const std::size_t lazy_sizes[] = {8, 10, 8, 12};  // influences, wedges, faces, points
    for (std::size_t size : lazy_sizes) {
        std::uint32_t end = r.lazy_header();
        r.skip_array(size);
        (void)end;
    }
    r.f32();  // distance factor
    r.f32();  // hysteresis
    r.u32();  // shared vertex count
    r.u32();  // max influences
    r.u32();
    r.u32();
}

AnalogTrack read_track(Reader& r) {
    AnalogTrack t;
    t.flags = r.u32();
    t.rotations = r.array<Quat>(16, [&] { return r.quat(); });
    t.positions = r.array<Vec3>(12, [&] { return r.vec3(); });
    t.times = r.array<float>(4, [&] { return r.f32(); });
    return t;
}

bool finite(const Vec3& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

}  // namespace

std::optional<SkeletalMesh> read_skeletal_mesh(const Package& pkg, ObjectRef ref, std::string& error) {
    try {
        std::vector<std::uint8_t> bytes;
        SkeletalMesh m;
        std::size_t start = open_object(pkg, ref, "SkeletalMesh", bytes, m.name);
        Reader r(pkg, bytes, start);

        // UPrimitive
        for (auto& f : m.bounds) f = r.f32();
        r.u8();
        for (auto& f : m.sphere) f = r.f32();

        // ULodMesh
        m.version = r.i32();
        if (m.version < 2 || m.version > 4) throw ParseError("unsupported mesh version " + std::to_string(m.version));
        r.u32();           // vertex count (vertex meshes)
        r.skip_array(4);   // packed vertex-mesh vertices (empty)
        m.textures = r.array<ObjectRef>(1, [&] { return r.object(); });
        m.scale = r.vec3();
        m.origin = r.vec3();
        for (auto& a : m.rotation_origin) a = r.i32();
        r.skip_array(2);   // face levels
        r.skip_array(8);   // faces (vertex meshes)
        r.skip_array(2);   // collapse wedge
        r.skip_array(10);  // wedges (vertex meshes)
        m.materials = r.array<MeshMaterial>(8, [&] {
            MeshMaterial mat;
            mat.poly_flags = r.u32();
            mat.texture = r.i32();
            return mat;
        });
        r.f32();  // scale max
        r.f32();  // LOD hysteresis
        r.f32();  // LOD strength
        r.u32();  // LOD min verts
        r.f32();  // LOD morph
        r.f32();  // LOD Z displace
        if (m.version >= 3) {  // impostor
            r.u32();
            r.object();
            for (int i = 0; i < 9; ++i) r.u32();  // location, rotation, scale
            r.u32();                               // colour
            for (int i = 0; i < 3; ++i) r.u32();  // space, draw and light modes
        }
        if (m.version >= 4) r.f32();  // skin tesselation factor

        // USkeletalMesh
        r.skip_array(12);  // old-format points (empty)
        m.bones = r.array<MeshBone>(41, [&] {
            MeshBone b;
            b.name = r.name();
            b.flags = r.u32();
            b.orientation = r.quat();
            b.position = r.vec3();
            b.length = r.f32();
            b.size = r.vec3();
            b.children = r.i32();
            b.parent = r.i32();
            return b;
        });
        m.animation = r.object();
        r.u32();  // skeletal depth
        std::size_t weight_indices = r.count(5);
        for (std::size_t i = 0; i < weight_indices; ++i) {
            r.skip_array(2);
            r.u32();
        }
        r.skip_array(4);  // bone influences (packed)
        m.attach_aliases = r.array<std::string>(1, [&] { return r.name(); });
        m.attach_bones = r.array<std::string>(1, [&] { return r.name(); });
        r.skip_array(48);  // attach coordinates
        m.lod_count = r.count(60);
        for (std::size_t i = 0; i < m.lod_count; ++i) skip_lod_model(r);
        r.object();  // unused object reference

        r.lazy_header();
        m.points = r.array<Vec3>(12, [&] { return r.vec3(); });
        r.lazy_header();
        m.wedges = r.array<SkeletalWedge>(10, [&] {
            SkeletalWedge w;
            w.point = r.u16();
            w.uv = {r.f32(), r.f32()};
            return w;
        });
        r.lazy_header();
        m.triangles = r.array<SkeletalTriangle>(12, [&] {
            SkeletalTriangle t;
            for (auto& w : t.wedges) w = r.u16();
            t.material = r.u8();
            t.aux_material = r.u8();
            t.smoothing_groups = r.u32();
            return t;
        });
        r.lazy_header();
        m.influences = r.array<VertexInfluence>(8, [&] {
            VertexInfluence v;
            v.weight = r.f32();
            v.point = r.u16();
            v.bone = r.u16();
            return v;
        });
        r.lazy_header();
        r.skip_array(2);  // collapse wedge
        r.lazy_header();
        r.skip_array(2);
        r.u32();      // auth key
        r.object();   // Karma properties
        std::size_t spheres = r.count(17);
        for (std::size_t i = 0; i < spheres; ++i) {
            r.name();
            for (int k = 0; k < 4; ++k) r.f32();
        }
        std::size_t boxes = r.count(25);
        for (std::size_t i = 0; i < boxes; ++i) {
            r.name();
            for (int k = 0; k < 6; ++k) r.f32();
        }
        std::size_t models = r.count(1);
        for (std::size_t i = 0; i < models; ++i) r.object();
        if (r.tell() != r.size())
            throw ParseError(std::to_string(r.size() - r.tell()) + " unread bytes at the end");
        return m;
    } catch (const ParseError& e) {
        error = e.what();
        return std::nullopt;
    }
}

std::optional<MeshAnimation> read_mesh_animation(const Package& pkg, ObjectRef ref, std::string& error) {
    try {
        std::vector<std::uint8_t> bytes;
        MeshAnimation a;
        std::size_t start = open_object(pkg, ref, "MeshAnimation", bytes, a.name);
        Reader r(pkg, bytes, start);
        a.version = r.i32();
        a.bones = r.array<AnimBone>(9, [&] {
            AnimBone b;
            b.name = r.name();
            b.flags = r.u32();
            b.parent = r.i32();
            return b;
        });
        a.moves = r.array<MotionChunk>(33, [&] {
            MotionChunk m;
            m.root_speed = r.vec3();
            m.track_time = r.f32();
            m.start_bone = r.i32();
            m.flags = r.u32();
            m.bone_indices = r.array<std::int32_t>(4, [&] { return r.i32(); });
            m.tracks = r.array<AnalogTrack>(7, [&] { return read_track(r); });
            m.root_track = read_track(r);
            if (r.count(1) != 0) throw ParseError("unexpected data after a root track");
            return m;
        });
        a.sequences = r.array<AnimSequence>(19, [&] {
            AnimSequence s;
            s.unknown = r.f32();
            s.name = r.name();
            s.groups = r.array<std::string>(1, [&] { return r.name(); });
            s.start_frame = r.i32();
            s.num_frames = r.i32();
            s.notifies = r.array<AnimNotify>(6, [&] {
                AnimNotify n;
                n.time = r.f32();
                n.function = r.name();
                n.object = r.object();
                return n;
            });
            s.rate = r.f32();
            return s;
        });
        if (r.tell() != r.size())
            throw ParseError(std::to_string(r.size() - r.tell()) + " unread bytes at the end");
        return a;
    } catch (const ParseError& e) {
        error = e.what();
        return std::nullopt;
    }
}

std::vector<std::string> validate(const SkeletalMesh& m) {
    std::vector<std::string> problems;
    if (m.bones.empty()) problems.push_back("no bones");
    for (std::size_t i = 0; i < m.bones.size(); ++i) {
        const auto& b = m.bones[i];
        if (b.parent < 0 || (i > 0 && static_cast<std::size_t>(b.parent) >= i)) {
            problems.push_back("bone " + b.name + " has a bad parent");
            break;
        }
        float len2 = 0;
        for (float q : b.orientation) len2 += q * q;
        if (!finite(b.position) || std::fabs(len2 - 1.0f) > 0.01f) {
            problems.push_back("bone " + b.name + " has a bad transform");
            break;
        }
    }
    for (const auto& p : m.points) {
        if (!finite(p)) {
            problems.push_back("a point is not finite");
            break;
        }
    }
    for (const auto& w : m.wedges) {
        if (w.point >= m.points.size()) {
            problems.push_back("a wedge points past the point list");
            break;
        }
    }
    for (const auto& t : m.triangles) {
        if (t.wedges[0] >= m.wedges.size() || t.wedges[1] >= m.wedges.size() || t.wedges[2] >= m.wedges.size()) {
            problems.push_back("a triangle points past the wedge list");
            break;
        }
        if (t.material >= m.materials.size()) {
            problems.push_back("a triangle has a bad material index");
            break;
        }
    }
    // Materials may name a texture slot past the mesh's own textures: actors fill those
    // slots from their Skins property, so that is not checked here.
    std::vector<float> weight(m.points.size(), 0.0f);
    for (const auto& inf : m.influences) {
        if (inf.point >= m.points.size() || inf.bone >= m.bones.size()) {
            problems.push_back("an influence points past the points or bones");
            return problems;
        }
        weight[inf.point] += inf.weight;
    }
    // Some meshes carry unused points with no influences; skip those.
    std::size_t bad_weights = 0;
    for (float w : weight) bad_weights += w != 0.0f && std::fabs(w - 1.0f) > 0.05f;
    if (bad_weights) problems.push_back(std::to_string(bad_weights) + " points' weights do not add up to 1");
    return problems;
}

std::vector<std::string> validate(const MeshAnimation& a) {
    std::vector<std::string> problems;
    if (a.moves.size() != a.sequences.size())
        problems.push_back(std::to_string(a.moves.size()) + " motion chunks for " + std::to_string(a.sequences.size()) +
                           " sequences");
    for (std::size_t i = 0; i < a.bones.size(); ++i) {
        if (a.bones[i].parent < 0 || static_cast<std::size_t>(a.bones[i].parent) >= a.bones.size()) {
            problems.push_back("bone " + a.bones[i].name + " has a bad parent");
            break;
        }
    }
    for (std::size_t i = 0; i < a.moves.size(); ++i) {
        const auto& m = a.moves[i];
        const std::string seq = i < a.sequences.size() ? a.sequences[i].name : std::to_string(i);
        if (m.tracks.size() != a.bones.size()) {
            problems.push_back(seq + ": " + std::to_string(m.tracks.size()) + " tracks for " +
                               std::to_string(a.bones.size()) + " bones");
            continue;
        }
        for (const auto& t : m.tracks) {
            const std::size_t keys = t.times.size();
            bool ok = (t.rotations.size() == 1 || t.rotations.size() == keys) &&
                      (t.positions.size() == 1 || t.positions.size() == keys) && !t.rotations.empty() &&
                      !t.positions.empty();
            for (std::size_t k = 1; ok && k < keys; ++k) ok = t.times[k] >= t.times[k - 1];
            for (std::size_t k = 0; ok && k < keys; ++k) ok = t.times[k] <= m.track_time + 0.5f;
            if (!ok) {
                problems.push_back(seq + ": a track's keys are inconsistent");
                break;
            }
        }
    }
    for (const auto& s : a.sequences) {
        if (s.num_frames <= 0 || s.rate <= 0 || !std::isfinite(s.rate)) {
            problems.push_back(s.name + ": bad frame count or rate");
            break;
        }
    }
    return problems;
}

}  // namespace lapifors::unreal
