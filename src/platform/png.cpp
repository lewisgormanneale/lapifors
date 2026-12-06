#include "platform/png.h"

#include <cstdio>

#include <miniz.h>

namespace lapifors {

bool write_png(const std::filesystem::path& path, const std::vector<std::uint8_t>& rgba, int w, int h) {
    if (w <= 0 || h <= 0 || rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return false;
    std::size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(rgba.data(), w, h, 4, &len);
    if (!png) return false;
    std::FILE* f = nullptr;
#ifdef _WIN32
    _wfopen_s(&f, path.c_str(), L"wb");
#else
    f = std::fopen(path.c_str(), "wb");
#endif
    const bool ok = f && std::fwrite(png, 1, len, f) == len;
    if (f) std::fclose(f);
    mz_free(png);
    return ok;
}

}  // namespace lapifors
