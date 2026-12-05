#include "import/zip_reader.h"

#include <algorithm>
#include <fstream>

#include <miniz.h>

namespace lapifors {
namespace {

std::uint16_t le16(const std::uint8_t* p) { return std::uint16_t(p[0] | p[1] << 8); }
std::uint32_t le32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 |
           std::uint32_t(p[3]) << 24;
}

constexpr std::uint32_t kEocdSig = 0x06054b50;
constexpr std::uint32_t kCentralSig = 0x02014b50;
constexpr std::uint32_t kLocalSig = 0x04034b50;
constexpr std::size_t kChunk = 256 * 1024;

}  // namespace

std::optional<ZipReader> ZipReader::open(ByteSource& source, std::string& error) {
    const std::uint64_t size = source.size();
    if (size < 22) {
        error = "file too small to be a ZIP archive";
        return std::nullopt;
    }
    std::size_t tail = static_cast<std::size_t>(std::min<std::uint64_t>(size, 22 + 65535));
    std::vector<std::uint8_t> buf(tail);
    if (!source.read(size - tail, buf)) {
        error = "cannot read ZIP end record";
        return std::nullopt;
    }
    std::optional<std::size_t> eocd;
    for (std::size_t i = tail - 22 + 1; i-- > 0;) {
        if (le32(&buf[i]) == kEocdSig) {
            eocd = i;
            break;
        }
    }
    if (!eocd) {
        error = "not a ZIP archive (no end of central directory record)";
        return std::nullopt;
    }
    const std::uint8_t* e = &buf[*eocd];
    std::uint16_t count = le16(e + 10);
    std::uint32_t cd_size = le32(e + 12);
    std::uint32_t cd_offset = le32(e + 16);
    if (count == 0xFFFF || cd_offset == 0xFFFFFFFF) {
        error = "ZIP64 archives are not supported";
        return std::nullopt;
    }
    std::vector<std::uint8_t> cd(cd_size);
    if (!source.read(cd_offset, cd)) {
        error = "cannot read ZIP central directory";
        return std::nullopt;
    }

    ZipReader zip;
    zip.source_ = &source;
    std::size_t p = 0;
    for (std::uint16_t n = 0; n < count; ++n) {
        if (p + 46 > cd.size() || le32(&cd[p]) != kCentralSig) {
            error = "corrupt ZIP central directory";
            return std::nullopt;
        }
        const std::uint8_t* h = &cd[p];
        ZipEntry entry;
        entry.flags = le16(h + 8);
        entry.method = le16(h + 10);
        entry.crc32 = le32(h + 16);
        entry.compressed_size = le32(h + 20);
        entry.size = le32(h + 24);
        std::uint16_t name_len = le16(h + 28);
        std::uint16_t extra_len = le16(h + 30);
        std::uint16_t comment_len = le16(h + 32);
        entry.local_header_offset = le32(h + 42);
        if (p + 46 + name_len > cd.size()) {
            error = "corrupt ZIP central directory";
            return std::nullopt;
        }
        entry.name.assign(reinterpret_cast<const char*>(h + 46), name_len);
        p += 46u + name_len + extra_len + comment_len;
        zip.entries_.push_back(std::move(entry));
    }
    return zip;
}

bool ZipReader::extract(const ZipEntry& entry, const std::filesystem::path& dest,
                        std::string& error) const {
    if (entry.flags & 0x1) {
        error = "entry is encrypted";
        return false;
    }
    if (entry.method != 0 && entry.method != 8) {
        error = "unsupported compression method " + std::to_string(entry.method);
        return false;
    }
    std::uint8_t local[30];
    if (!source_->read(entry.local_header_offset, local) || le32(local) != kLocalSig) {
        error = "bad local header";
        return false;
    }
    std::uint64_t data_offset = std::uint64_t(entry.local_header_offset) + 30 + le16(local + 26) +
                                le16(local + 28);

    std::error_code ec;
    std::filesystem::create_directories(dest.parent_path(), ec);
    std::ofstream out(dest, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot create output file";
        return false;
    }

    std::vector<std::uint8_t> in_buf(kChunk), out_buf(kChunk);
    mz_ulong crc = MZ_CRC32_INIT;
    std::uint64_t remaining_in = entry.compressed_size;
    std::uint64_t written = 0;
    std::uint64_t read_pos = data_offset;

    auto emit = [&](const std::uint8_t* data, std::size_t n) {
        crc = mz_crc32(crc, data, n);
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
        written += n;
    };

    if (entry.method == 0) {
        while (remaining_in > 0) {
            std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(kChunk, remaining_in));
            if (!source_->read(read_pos, std::span(in_buf.data(), n))) {
                error = "read error";
                return false;
            }
            emit(in_buf.data(), n);
            read_pos += n;
            remaining_in -= n;
        }
    } else {
        mz_stream s{};
        if (mz_inflateInit2(&s, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) {
            error = "inflate init failed";
            return false;
        }
        int status = MZ_OK;
        while (status != MZ_STREAM_END) {
            if (s.avail_in == 0 && remaining_in > 0) {
                std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(kChunk, remaining_in));
                if (!source_->read(read_pos, std::span(in_buf.data(), n))) {
                    mz_inflateEnd(&s);
                    error = "read error";
                    return false;
                }
                read_pos += n;
                remaining_in -= n;
                s.next_in = in_buf.data();
                s.avail_in = static_cast<unsigned int>(n);
            }
            s.next_out = out_buf.data();
            s.avail_out = static_cast<unsigned int>(out_buf.size());
            // Always MZ_NO_FLUSH: miniz's MZ_FINISH expects the whole output to fit in
            // one buffer on the first call. Raw deflate marks its own end.
            status = mz_inflate(&s, MZ_NO_FLUSH);
            emit(out_buf.data(), out_buf.size() - s.avail_out);
            bool stalled = status == MZ_BUF_ERROR && s.avail_in == 0 && remaining_in == 0;
            if ((status != MZ_OK && status != MZ_STREAM_END && status != MZ_BUF_ERROR) || stalled) {
                mz_inflateEnd(&s);
                error = stalled ? "truncated deflate data" : "corrupt deflate data";
                return false;
            }
            if (written > entry.size) break;
        }
        mz_inflateEnd(&s);
    }

    out.close();
    if (!out) {
        error = "write error";
        return false;
    }
    if (written != entry.size) {
        error = "size mismatch";
        return false;
    }
    if (static_cast<std::uint32_t>(crc) != entry.crc32) {
        error = "CRC mismatch";
        return false;
    }
    return true;
}

}  // namespace lapifors
