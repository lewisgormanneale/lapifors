#include "import/iso9660.h"

#include <array>
#include <cctype>

#include "platform/text.h"

namespace lapifors {
namespace {

std::uint32_t le32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 |
           std::uint32_t(p[3]) << 24;
}

std::string decode_name(const std::uint8_t* p, std::size_t len, bool joliet) {
    std::string out;
    if (joliet) {
        for (std::size_t i = 0; i + 1 < len; i += 2) {
            append_utf8(out, static_cast<char32_t>(p[i] << 8 | p[i + 1]));
        }
    } else {
        out.assign(reinterpret_cast<const char*>(p), len);
    }
    if (auto semi = out.find(';'); semi != std::string::npos) out.resize(semi);
    if (!joliet && !out.empty() && out.back() == '.') out.pop_back();  // "FILE." for no extension
    return out;
}

IsoEntry parse_record(const std::uint8_t* r, bool joliet) {
    IsoEntry e;
    e.lba = le32(r + 2);
    e.size = le32(r + 10);
    e.is_dir = (r[25] & 0x02) != 0;
    e.name = decode_name(r + 33, r[32], joliet);
    return e;
}

class IsoFileSource final : public ByteSource {
public:
    IsoFileSource(DiscImage& disc, IsoEntry entry) : disc_(disc), entry_(std::move(entry)) {}
    std::uint64_t size() const override { return entry_.size; }
    bool read(std::uint64_t offset, std::span<std::uint8_t> out) override {
        if (offset > entry_.size || out.size() > entry_.size - offset) return false;
        return disc_.read(std::uint64_t(entry_.lba) * DiscImage::kSectorSize + offset, out);
    }

private:
    DiscImage& disc_;
    IsoEntry entry_;
};

}  // namespace

std::optional<IsoFilesystem> IsoFilesystem::mount(DiscImage& disc, std::string& error) {
    IsoFilesystem fs;
    fs.disc_ = &disc;
    bool have_primary = false;
    std::array<std::uint8_t, DiscImage::kSectorSize> vd{};
    for (std::uint32_t sector = 16; sector < 16 + 64; ++sector) {
        if (!disc.read(std::uint64_t(sector) * DiscImage::kSectorSize, vd)) break;
        if (vd[1] != 'C' || vd[2] != 'D' || vd[3] != '0' || vd[4] != '0' || vd[5] != '1') break;
        std::uint8_t type = vd[0];
        if (type == 255) break;
        bool is_joliet = type == 2 && vd[88] == '%' && vd[89] == '/' &&
                         (vd[90] == '@' || vd[90] == 'C' || vd[90] == 'E');
        if (type == 1 && !have_primary) {
            have_primary = true;
            if (!fs.joliet_) fs.root_ = parse_record(vd.data() + 156, false);
            fs.volume_id_ = decode_name(vd.data() + 40, 32, false);
            while (!fs.volume_id_.empty() && fs.volume_id_.back() == ' ') fs.volume_id_.pop_back();
        } else if (is_joliet && !fs.joliet_) {
            fs.joliet_ = true;
            fs.root_ = parse_record(vd.data() + 156, true);
        }
    }
    if (!have_primary && !fs.joliet_) {
        error = "no ISO 9660 primary volume descriptor";
        return std::nullopt;
    }
    fs.root_.name.clear();
    fs.root_.is_dir = true;
    return fs;
}

std::vector<IsoEntry> IsoFilesystem::list(const IsoEntry& dir) const {
    std::vector<IsoEntry> entries;
    std::vector<std::uint8_t> data(dir.size);
    if (!disc_->read(std::uint64_t(dir.lba) * DiscImage::kSectorSize, data)) return entries;
    std::size_t i = 0;
    while (i < data.size()) {
        std::uint8_t len = data[i];
        if (len == 0) {  // records never cross a sector boundary; skip padding
            i = (i / DiscImage::kSectorSize + 1) * DiscImage::kSectorSize;
            continue;
        }
        if (len < 34 || i + len > data.size()) break;
        const std::uint8_t* r = data.data() + i;
        i += len;
        std::uint8_t name_len = r[32];
        if (name_len == 1 && (r[33] == 0 || r[33] == 1)) continue;  // "." and ".."
        if (33u + name_len > len) continue;
        entries.push_back(parse_record(r, joliet_));
    }
    return entries;
}

std::optional<IsoEntry> IsoFilesystem::find(std::string_view path) const {
    IsoEntry current = root_;
    while (!path.empty()) {
        auto slash = path.find('/');
        std::string_view part = path.substr(0, slash);
        path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
        if (part.empty()) continue;
        if (!current.is_dir) return std::nullopt;
        bool found = false;
        for (auto& e : list(current)) {
            if (iequals(e.name, part)) {
                current = std::move(e);
                found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }
    return current;
}

std::unique_ptr<ByteSource> IsoFilesystem::open(const IsoEntry& file) const {
    return std::make_unique<IsoFileSource>(*disc_, file);
}

}  // namespace lapifors
