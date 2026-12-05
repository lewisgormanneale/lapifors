#pragma once

// Minimal read-only ISO 9660 filesystem with Joliet long-name support.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "import/byte_source.h"
#include "import/disc_image.h"

namespace lapifors {

struct IsoEntry {
    std::string name;  // UTF-8, version suffix (";1") removed
    std::uint32_t lba = 0;
    std::uint32_t size = 0;
    bool is_dir = false;
};

class IsoFilesystem {
public:
    // Reads the volume descriptors. Prefers the Joliet tree when present.
    static std::optional<IsoFilesystem> mount(DiscImage& disc, std::string& error);

    const IsoEntry& root() const { return root_; }
    bool joliet() const { return joliet_; }
    std::string volume_id() const { return volume_id_; }

    std::vector<IsoEntry> list(const IsoEntry& dir) const;
    // Case-insensitive lookup of a '/'-separated path from the root.
    std::optional<IsoEntry> find(std::string_view path) const;
    std::unique_ptr<ByteSource> open(const IsoEntry& file) const;

private:
    DiscImage* disc_ = nullptr;
    IsoEntry root_;
    bool joliet_ = false;
    std::string volume_id_;
};

}  // namespace lapifors
