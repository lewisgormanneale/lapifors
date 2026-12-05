#pragma once

// Helpers for reading one object's serialised data: a reader that throws
// ParseError on anything malformed, so class readers can be written straight
// through, and the common opening (class check, data, properties).

#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "import/byte_source.h"
#include "unreal/archive.h"
#include "unreal/package.h"
#include "unreal/properties.h"
#include "unreal/skeletal.h"  // Vec3, Quat

namespace lapifors::unreal::detail {

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline constexpr std::int32_t kMaxElements = 1 << 22;

// Reads one object's data, throwing ParseError on anything malformed.
class Reader {
public:
    Reader(const Package& pkg, std::span<const std::uint8_t> data, std::size_t start)
        : pkg_(pkg), src_(data), ar_(src_) {
        ar_.seek(start);
    }

    std::uint64_t tell() const { return ar_.tell(); }
    void seek(std::uint64_t pos) {
        if (pos > size()) throw ParseError("truncated");
        ar_.seek(pos);
    }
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
    std::string fstring() {
        std::string s = ar_.fstring();
        if (!ar_.ok()) throw ParseError("bad string");
        return s;
    }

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
inline std::size_t open_object(const Package& pkg, ObjectRef ref, const char* class_name, std::vector<std::uint8_t>& bytes,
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

}  // namespace lapifors::unreal::detail
