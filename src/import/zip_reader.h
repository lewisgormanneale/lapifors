#pragma once

// Read-only ZIP archive reader (stored and deflate entries, no ZIP64 or encryption),
// streaming each entry to a file and checking its CRC-32.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "import/byte_source.h"

namespace lapifors {

struct ZipEntry {
    std::string name;  // as stored; may use '\\' separators
    std::uint16_t method = 0;
    std::uint16_t flags = 0;
    std::uint32_t crc32 = 0;
    std::uint32_t compressed_size = 0;
    std::uint32_t size = 0;
    std::uint32_t local_header_offset = 0;
    bool is_dir() const { return !name.empty() && (name.back() == '/' || name.back() == '\\'); }
};

class ZipReader {
public:
    static std::optional<ZipReader> open(ByteSource& source, std::string& error);

    const std::vector<ZipEntry>& entries() const { return entries_; }

    // Writes the entry to `dest` (creating parent folders). Returns false and sets error
    // on any failure, including a CRC mismatch.
    bool extract(const ZipEntry& entry, const std::filesystem::path& dest, std::string& error) const;

private:
    ByteSource* source_ = nullptr;
    std::vector<ZipEntry> entries_;
};

}  // namespace lapifors
