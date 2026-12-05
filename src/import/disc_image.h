#pragma once

// Reads the 2048-byte user data of a CD/DVD data track from a disc image:
// .iso (2048-byte sectors), raw .bin (2352-byte MODE1 or MODE2 sectors),
// or a .cue sheet pointing at a .bin.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

#include "import/byte_source.h"

namespace lapifors {

class DiscImage {
public:
    static constexpr std::uint32_t kSectorSize = 2048;

    // Opens an image. On failure returns nullptr and sets error.
    static std::unique_ptr<DiscImage> open(const std::filesystem::path& path, std::string& error);

    std::uint32_t sector_count() const { return sector_count_; }
    std::uint32_t raw_sector_size() const { return raw_sector_size_; }

    // Reads user data as if the track were a flat 2048-byte-sector stream.
    bool read(std::uint64_t offset, std::span<std::uint8_t> out);

private:
    std::unique_ptr<FileByteSource> file_;
    std::uint32_t raw_sector_size_ = kSectorSize;
    std::uint32_t data_offset_ = 0;
    std::uint32_t sector_count_ = 0;
};

}  // namespace lapifors
