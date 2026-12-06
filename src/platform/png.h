#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace lapifors {

// Writes 8-bit RGBA pixels (top row first) as a PNG file.
bool write_png(const std::filesystem::path& path, const std::vector<std::uint8_t>& rgba, int w, int h);

}  // namespace lapifors
