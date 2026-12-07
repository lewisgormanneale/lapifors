#pragma once

// Sound objects (.uax packages): the stored file, either a RIFF WAVE or a Bink
// audio file, plus whatever the game appends after it (lip-sync data for dialogue).

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package.h"

namespace lapifors::unreal {

struct Sound {
    std::string name;       // object path
    std::string file_type;  // "wav" or "bik" (lower case)
    std::vector<std::uint8_t> data;
    // Bytes after the sound data. Sound effects carry 8; dialogue lines carry
    // lip-sync animation (read_lip_sync).
    std::vector<std::uint8_t> extra;
};

// A dialogue line's lip-sync curves: `channels` weights per frame at `fps`,
// the first frame `first_frame` frames from the start of the sound (negative:
// the face moves before the voice starts). Channels 0..14 are mouth shapes.
struct LipSync {
    int fps = 30;
    int first_frame = 0;
    int channels = 26;
    std::vector<float> values;  // frame-major
    int frames() const { return channels > 0 ? static_cast<int>(values.size()) / channels : 0; }
    // The channel's weight at `seconds` into the sound (linear between frames).
    float at(int channel, float seconds) const;
};

// The lip-sync data in a sound's extra bytes: a version (2), the line's
// length in milliseconds, fps, first frame, the voiced frame count, then a
// float array of 26 channels per frame. nullopt when there is none.
std::optional<LipSync> read_lip_sync(const Sound& sound);

std::optional<Sound> read_sound(const Package& pkg, ObjectRef ref, std::string& error);

}  // namespace lapifors::unreal
