#include "unreal/sound.h"

#include <algorithm>
#include <cstring>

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

std::optional<LipSync> read_lip_sync(const Sound& sound) {
    if (sound.extra.size() < 24) return std::nullopt;
    MemoryByteSource src(sound.extra);
    Archive ar(src);
    const std::int32_t version = static_cast<std::int32_t>(ar.u32());
    ar.u32();  // length in milliseconds
    const std::int32_t fps = static_cast<std::int32_t>(ar.u32());
    const std::int32_t first = static_cast<std::int32_t>(ar.u32());
    ar.u32();  // voiced frames
    const std::int32_t count = ar.compact_index();
    constexpr int kChannels = 26;
    if (!ar.ok() || version != 2 || fps <= 0 || fps > 240 || count <= 0 || count % kChannels != 0 ||
        ar.tell() + static_cast<std::uint64_t>(count) * 4 > sound.extra.size())
        return std::nullopt;
    LipSync lip;
    lip.fps = fps;
    lip.first_frame = first;
    lip.channels = kChannels;
    lip.values.resize(static_cast<std::size_t>(count));
    for (auto& v : lip.values) {
        const std::uint32_t bits = ar.u32();
        std::memcpy(&v, &bits, 4);
    }
    if (!ar.ok()) return std::nullopt;
    return lip;
}

float LipSync::at(int channel, float seconds) const {
    const int n = frames();
    if (n == 0 || channel < 0 || channel >= channels) return 0;
    const float f = seconds * static_cast<float>(fps) - static_cast<float>(first_frame);
    if (f < 0 || f > static_cast<float>(n - 1)) return 0;
    const int i = std::min(static_cast<int>(f), n - 1);
    const int j = std::min(i + 1, n - 1);
    const float t = f - static_cast<float>(i);
    const auto v = [&](int k) { return values[static_cast<std::size_t>(k * channels + channel)]; };
    return v(i) + (v(j) - v(i)) * t;
}

}  // namespace lapifors::unreal
