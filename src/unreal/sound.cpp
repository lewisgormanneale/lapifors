#include "unreal/sound.h"

#include "platform/text.h"
#include "unreal/archive.h"
#include "unreal/properties.h"

namespace lapifors::unreal {

std::optional<Sound> read_sound(const Package& pkg, ObjectRef ref, std::string& error) {
    if (ref <= 0 || static_cast<std::size_t>(ref) > pkg.exports().size()) {
        error = "not an export of this package";
        return std::nullopt;
    }
    const auto& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
    if (pkg.export_class(e) != "Sound") {
        error = "object is a " + pkg.export_class(e) + ", not a Sound";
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

    MemoryByteSource src(bytes);
    Archive ar(src);
    ar.seek(props->end());

    Sound s;
    s.name = pkg.object_path(ref);
    std::int32_t type = ar.compact_index();
    if (!ar.ok() || type < 0 || static_cast<std::size_t>(type) >= pkg.names().size()) {
        error = "bad sound file type";
        return std::nullopt;
    }
    s.file_type = to_lower(pkg.name(type));

    // Lazy array: absolute file position just past the data, then the byte count.
    ar.u32();
    std::int32_t size = ar.compact_index();
    const std::uint64_t data_start = ar.tell();
    if (!ar.ok() || size < 0 || data_start + static_cast<std::uint64_t>(size) > bytes.size()) {
        error = "bad sound data size";
        return std::nullopt;
    }
    const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(data_start);
    s.data.assign(begin, begin + size);
    s.extra.assign(begin + size, bytes.end());
    return s;
}

}  // namespace lapifors::unreal
