#include "unreal/archive.h"

#include <algorithm>
#include <cstring>

#include "platform/text.h"

namespace lapifors::unreal {

namespace {
constexpr std::size_t kWindow = 64 * 1024;
constexpr std::int32_t kMaxString = 1 << 20;
}  // namespace

bool Archive::fill(std::uint64_t pos, std::size_t need) {
    if (pos >= buf_start_ && pos + need <= buf_start_ + buf_.size()) return true;
    if (pos > source_.size() || need > source_.size() - pos) return false;
    std::size_t n = static_cast<std::size_t>(
        std::min<std::uint64_t>(std::max(kWindow, need), source_.size() - pos));
    buf_.resize(n);
    buf_start_ = pos;
    if (!source_.read(pos, buf_)) {
        buf_.clear();
        return false;
    }
    return true;
}

void Archive::bytes(void* out, std::size_t n) {
    if (!ok_ || !fill(pos_, n)) {
        ok_ = false;
        std::memset(out, 0, n);
        return;
    }
    std::memcpy(out, buf_.data() + (pos_ - buf_start_), n);
    pos_ += n;
}

std::uint8_t Archive::u8() {
    std::uint8_t v;
    bytes(&v, 1);
    return v;
}

std::uint16_t Archive::u16() {
    std::uint8_t b[2];
    bytes(b, 2);
    return static_cast<std::uint16_t>(b[0] | b[1] << 8);
}

std::uint32_t Archive::u32() {
    std::uint8_t b[4];
    bytes(b, 4);
    return std::uint32_t(b[0]) | std::uint32_t(b[1]) << 8 | std::uint32_t(b[2]) << 16 |
           std::uint32_t(b[3]) << 24;
}

std::int32_t Archive::compact_index() {
    std::uint8_t b = u8();
    bool negative = b & 0x80;
    std::uint32_t value = b & 0x3F;
    if (b & 0x40) {
        int shift = 6;
        for (int i = 0; i < 4; ++i) {
            b = u8();
            value |= std::uint32_t(b & 0x7F) << shift;
            shift += 7;
            if (!(b & 0x80)) break;
        }
    }
    auto v = static_cast<std::int32_t>(value);
    return negative ? -v : v;
}

std::string Archive::fstring() {
    std::int32_t len = compact_index();
    std::string out;
    if (len == 0) return out;
    if (len > kMaxString || len < -kMaxString) {
        ok_ = false;
        return out;
    }
    if (len > 0) {
        for (std::int32_t i = 0; i < len; ++i) {
            std::uint8_t c = u8();
            if (c == 0) continue;
            append_utf8(out, c);  // Latin-1
        }
    } else {
        for (std::int32_t i = 0; i < -len; ++i) {
            std::uint16_t c = u16();
            if (c == 0) continue;
            append_utf8(out, c);
        }
    }
    return out;
}

std::string Archive::zstring() {
    std::string out;
    for (int i = 0; i < kMaxString; ++i) {
        std::uint8_t c = u8();
        if (c == 0 || !ok_) break;
        append_utf8(out, c);
    }
    return out;
}

}  // namespace lapifors::unreal
