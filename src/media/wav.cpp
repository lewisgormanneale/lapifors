#include <algorithm>
#include <cstring>
#include <fstream>

#include "media/audio.h"

namespace lapifors::media {

namespace {

std::uint32_t le32(const std::uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t(p[3]) << 24); }
std::uint16_t le16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }

void put32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
}
void put16(std::vector<std::uint8_t>& v, std::uint16_t x) {
    v.push_back(static_cast<std::uint8_t>(x));
    v.push_back(static_cast<std::uint8_t>(x >> 8));
}

}  // namespace

std::optional<AudioClip> decode_wav(std::span<const std::uint8_t> f, std::string& error) {
    if (f.size() < 12 || std::memcmp(f.data(), "RIFF", 4) != 0 || std::memcmp(f.data() + 8, "WAVE", 4) != 0) {
        error = "not a RIFF WAVE file";
        return std::nullopt;
    }
    std::uint16_t format = 0, channels = 0, bits = 0;
    std::uint32_t rate = 0;
    bool have_fmt = false;
    std::size_t pos = 12;
    while (pos + 8 <= f.size()) {
        const std::uint8_t* chunk = f.data() + pos;
        std::uint32_t size = le32(chunk + 4);
        std::size_t body = pos + 8;
        std::size_t avail = std::min<std::size_t>(size, f.size() - body);
        if (std::memcmp(chunk, "fmt ", 4) == 0 && avail >= 16) {
            format = le16(f.data() + body);
            channels = le16(f.data() + body + 2);
            rate = le32(f.data() + body + 4);
            bits = le16(f.data() + body + 14);
            have_fmt = true;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            if (!have_fmt) break;
            if (format != 1 || (bits != 8 && bits != 16) || channels == 0 || channels > 8 || rate == 0) {
                error = "unsupported WAVE format " + std::to_string(format) + " (" + std::to_string(bits) + "-bit)";
                return std::nullopt;
            }
            AudioClip clip;
            clip.sample_rate = static_cast<int>(rate);
            clip.channels = channels;
            const std::uint8_t* d = f.data() + body;
            if (bits == 16) {
                clip.samples.resize(avail / 2);
                for (std::size_t i = 0; i < clip.samples.size(); ++i)
                    clip.samples[i] = static_cast<std::int16_t>(le16(d + 2 * i));
            } else {
                clip.samples.resize(avail);
                for (std::size_t i = 0; i < avail; ++i) clip.samples[i] = static_cast<std::int16_t>((d[i] - 128) << 8);
            }
            clip.samples.resize(clip.samples.size() - clip.samples.size() % channels);
            return clip;
        }
        pos = body + size + (size & 1);
    }
    error = have_fmt ? "WAVE file has no data chunk" : "WAVE file has no format chunk";
    return std::nullopt;
}

std::vector<std::uint8_t> encode_wav(const AudioClip& clip) {
    std::vector<std::uint8_t> v;
    const auto data_bytes = static_cast<std::uint32_t>(clip.samples.size() * 2);
    const auto channels = static_cast<std::uint16_t>(clip.channels);
    v.reserve(44 + data_bytes);
    v.insert(v.end(), {'R', 'I', 'F', 'F'});
    put32(v, 36 + data_bytes);
    v.insert(v.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(v, 16);
    put16(v, 1);
    put16(v, channels);
    put32(v, static_cast<std::uint32_t>(clip.sample_rate));
    put32(v, static_cast<std::uint32_t>(clip.sample_rate) * channels * 2);
    put16(v, static_cast<std::uint16_t>(channels * 2));
    put16(v, 16);
    v.insert(v.end(), {'d', 'a', 't', 'a'});
    put32(v, data_bytes);
    for (std::int16_t s : clip.samples) put16(v, static_cast<std::uint16_t>(s));
    return v;
}

bool write_wav(const std::filesystem::path& path, const AudioClip& clip) {
    auto bytes = encode_wav(clip);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

}  // namespace lapifors::media
