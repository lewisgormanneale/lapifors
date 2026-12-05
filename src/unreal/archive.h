#pragma once

// Sequential little-endian reader over a ByteSource, with Unreal's
// compact-index and string encodings.

#include <cstdint>
#include <string>
#include <vector>

#include "import/byte_source.h"

namespace lapifors::unreal {

class Archive {
public:
    explicit Archive(ByteSource& source) : source_(source) {}

    void seek(std::uint64_t pos) { pos_ = pos; }
    std::uint64_t tell() const { return pos_; }
    bool ok() const { return ok_; }
    std::uint64_t size() const { return source_.size(); }

    void bytes(void* out, std::size_t n);
    std::uint8_t u8();
    std::uint16_t u16();
    std::uint32_t u32();
    std::int32_t i32() { return static_cast<std::int32_t>(u32()); }
    // Unreal "compact index": 1-5 bytes, sign in bit 7 of the first byte.
    std::int32_t compact_index();
    // FString as stored from package version 64: compact-index length including the
    // terminator; a negative length means UTF-16LE. Returned as UTF-8.
    std::string fstring();
    // Name table string before version 64: zero-terminated.
    std::string zstring();

private:
    bool fill(std::uint64_t pos, std::size_t need);

    ByteSource& source_;
    std::uint64_t pos_ = 0;
    bool ok_ = true;
    std::vector<std::uint8_t> buf_;
    std::uint64_t buf_start_ = 0;
};

}  // namespace lapifors::unreal
