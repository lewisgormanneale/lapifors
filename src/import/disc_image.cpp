#include "import/disc_image.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>

#include "platform/paths.h"

namespace lapifors {
namespace {

struct Layout {
    std::uint32_t raw_sector_size;
    std::uint32_t data_offset;
};

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Parses the first FILE and TRACK of a cue sheet.
bool parse_cue(const std::filesystem::path& cue, std::filesystem::path& bin,
               std::optional<Layout>& layout, std::string& error) {
    std::ifstream in(cue);
    if (!in) {
        error = "cannot open cue sheet";
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ls(line);
        std::string keyword;
        ls >> keyword;
        keyword = lower(keyword);
        if (keyword == "file" && bin.empty()) {
            std::string rest;
            std::getline(ls, rest);
            auto q1 = rest.find('"');
            auto q2 = rest.rfind('"');
            std::string name;
            if (q1 != std::string::npos && q2 > q1) {
                name = rest.substr(q1 + 1, q2 - q1 - 1);
            } else {
                std::istringstream rs(rest);
                rs >> name;
            }
            bin = cue.parent_path() / path_from_utf8(name);
        } else if (keyword == "track" && !layout) {
            std::string number, mode;
            ls >> number >> mode;
            mode = lower(mode);
            if (mode == "mode1/2352") layout = Layout{2352, 16};
            else if (mode == "mode2/2352") layout = Layout{2352, 24};
            else if (mode == "mode1/2048" || mode == "mode2/2048") layout = Layout{2048, 0};
            else {
                error = "unsupported track mode '" + mode + "' (expected a data track)";
                return false;
            }
        }
    }
    if (bin.empty()) {
        error = "cue sheet has no FILE line";
        return false;
    }
    return true;
}

bool has_volume_descriptor(FileByteSource& file, const Layout& l) {
    std::array<std::uint8_t, 6> magic{};
    std::uint64_t off = 16ull * l.raw_sector_size + l.data_offset;
    if (!file.read(off, magic)) return false;
    return magic[1] == 'C' && magic[2] == 'D' && magic[3] == '0' && magic[4] == '0' && magic[5] == '1';
}

}  // namespace

std::unique_ptr<DiscImage> DiscImage::open(const std::filesystem::path& path, std::string& error) {
    std::filesystem::path image = path;
    std::optional<Layout> layout;
    if (lower(path_to_utf8(path.extension())) == ".cue") {
        image.clear();
        if (!parse_cue(path, image, layout, error)) return nullptr;
    }

    auto file = FileByteSource::open(image);
    if (!file) {
        error = "cannot open " + path_to_utf8(image);
        return nullptr;
    }

    constexpr std::array<Layout, 3> kCandidates{{{2048, 0}, {2352, 16}, {2352, 24}}};
    if (!layout || !has_volume_descriptor(*file, *layout)) {
        layout.reset();
        for (const auto& c : kCandidates) {
            if (has_volume_descriptor(*file, c)) {
                layout = c;
                break;
            }
        }
    }
    if (!layout) {
        error = "not a recognised disc image (no ISO 9660 volume descriptor found)";
        return nullptr;
    }

    auto disc = std::unique_ptr<DiscImage>(new DiscImage());
    disc->raw_sector_size_ = layout->raw_sector_size;
    disc->data_offset_ = layout->data_offset;
    disc->sector_count_ = static_cast<std::uint32_t>(file->size() / layout->raw_sector_size);
    disc->file_ = std::move(file);
    return disc;
}

bool DiscImage::read(std::uint64_t offset, std::span<std::uint8_t> out) {
    if (raw_sector_size_ == kSectorSize) return file_->read(offset, out);
    std::size_t done = 0;
    while (done < out.size()) {
        std::uint64_t pos = offset + done;
        std::uint64_t sector = pos / kSectorSize;
        std::uint32_t within = static_cast<std::uint32_t>(pos % kSectorSize);
        if (sector >= sector_count_) return false;
        std::size_t n = std::min<std::size_t>(kSectorSize - within, out.size() - done);
        std::uint64_t raw = sector * raw_sector_size_ + data_offset_ + within;
        if (!file_->read(raw, out.subspan(done, n))) return false;
        done += n;
    }
    return true;
}

}  // namespace lapifors
