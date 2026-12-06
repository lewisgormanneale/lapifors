#pragma once

// Decoded audio and the file formats the game stores sounds in: RIFF WAVE
// (PCM) and Bink audio (through FFmpeg, when Lapifors is built with it).

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace lapifors::media {

struct AudioClip {
    int sample_rate = 0;
    int channels = 0;
    std::vector<std::int16_t> samples;  // interleaved

    std::size_t frames() const { return channels > 0 ? samples.size() / static_cast<std::size_t>(channels) : 0; }
    double seconds() const { return sample_rate > 0 ? double(frames()) / sample_rate : 0.0; }
};

// Reads a RIFF WAVE file holding 8- or 16-bit PCM.
std::optional<AudioClip> decode_wav(std::span<const std::uint8_t> file, std::string& error);

// Decodes an Ogg Vorbis file (the game's music) to 16-bit PCM.
std::optional<AudioClip> decode_ogg(std::span<const std::uint8_t> file, std::string& error);

// Writes 16-bit PCM WAVE.
std::vector<std::uint8_t> encode_wav(const AudioClip& clip);
bool write_wav(const std::filesystem::path& path, const AudioClip& clip);

// True when this build can decode Bink files.
bool bink_supported();
// Description of the Bink decoder in this build, for --version style output.
std::string bink_decoder_info();

// Decodes the first audio track of a Bink file held in memory.
std::optional<AudioClip> decode_bink_audio(std::span<const std::uint8_t> file, std::string& error);

}  // namespace lapifors::media
