#include <climits>
#include <cstdlib>

#include "media/audio.h"

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#include "stb_vorbis.c"

namespace lapifors::media {

std::optional<AudioClip> decode_ogg(std::span<const std::uint8_t> file, std::string& error) {
    if (file.size() > static_cast<std::size_t>(INT_MAX)) {
        error = "file too large";
        return std::nullopt;
    }
    int channels = 0, rate = 0;
    short* out = nullptr;
    const int frames = stb_vorbis_decode_memory(file.data(), static_cast<int>(file.size()), &channels, &rate, &out);
    if (frames < 0 || !out || channels <= 0 || rate <= 0) {
        std::free(out);
        error = "not a readable Ogg Vorbis file";
        return std::nullopt;
    }
    AudioClip clip;
    clip.channels = channels;
    clip.sample_rate = rate;
    clip.samples.assign(out, out + static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels));
    std::free(out);
    return clip;
}

}  // namespace lapifors::media
