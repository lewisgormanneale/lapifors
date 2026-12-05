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
    // lip-sync animation (not decoded yet).
    std::vector<std::uint8_t> extra;
};

std::optional<Sound> read_sound(const Package& pkg, ObjectRef ref, std::string& error);

}  // namespace lapifors::unreal
