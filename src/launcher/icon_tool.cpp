// Writes Lapifors' app icons, painted by launcher/art.cpp, for packaging:
//
//   lapifors_icons <folder>
//
// lapifors.png (512 px, Linux), lapifors.ico (Windows) and lapifors.icns (macOS).

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <miniz.h>

#include "launcher/art.h"

namespace {

std::vector<std::uint8_t> png(int size) {
    const auto img = lapifors::art::rabbit_icon(size);
    std::size_t len = 0;
    void* data = tdefl_write_image_to_png_file_in_memory(img.rgba.data(), img.w, img.h, 4, &len);
    std::vector<std::uint8_t> out(static_cast<std::uint8_t*>(data), static_cast<std::uint8_t*>(data) + len);
    mz_free(data);
    return out;
}

void put_be32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<std::uint8_t>(x >> s));
}
void put_le16(std::vector<std::uint8_t>& v, std::uint32_t x) {
    v.push_back(static_cast<std::uint8_t>(x));
    v.push_back(static_cast<std::uint8_t>(x >> 8));
}
void put_le32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    put_le16(v, x & 0xffff);
    put_le16(v, x >> 16);
}

bool write(const std::filesystem::path& p, const std::vector<std::uint8_t>& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: lapifors_icons <output folder>\n");
        return 2;
    }
    const std::filesystem::path dir = argv[1];
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    bool ok = write(dir / "lapifors.png", png(512));

    // .icns: PNG entries (macOS 10.7+). Type, then size including the 8-byte header.
    {
        const std::pair<const char*, int> entries[] = {{"icp4", 16},  {"icp5", 32},  {"icp6", 64},  {"ic07", 128}, {"ic08", 256},
                                                       {"ic09", 512}, {"ic10", 1024}, {"ic11", 32}, {"ic12", 64},  {"ic13", 256},
                                                       {"ic14", 512}};
        std::vector<std::uint8_t> body;
        for (const auto& [type, size] : entries) {
            const auto data = png(size);
            body.insert(body.end(), type, type + 4);
            put_be32(body, static_cast<std::uint32_t>(data.size() + 8));
            body.insert(body.end(), data.begin(), data.end());
        }
        std::vector<std::uint8_t> icns{'i', 'c', 'n', 's'};
        put_be32(icns, static_cast<std::uint32_t>(body.size() + 8));
        icns.insert(icns.end(), body.begin(), body.end());
        ok = write(dir / "lapifors.icns", icns) && ok;
    }

    // .ico: PNG entries (Windows Vista+).
    {
        const int sizes[] = {16, 24, 32, 48, 64, 128, 256};
        std::vector<std::vector<std::uint8_t>> images;
        for (int s : sizes) images.push_back(png(s));
        std::vector<std::uint8_t> ico;
        put_le16(ico, 0);
        put_le16(ico, 1);
        put_le16(ico, static_cast<std::uint32_t>(images.size()));
        std::uint32_t offset = 6 + 16 * static_cast<std::uint32_t>(images.size());
        for (std::size_t i = 0; i < images.size(); ++i) {
            const int s = sizes[i];
            ico.push_back(static_cast<std::uint8_t>(s >= 256 ? 0 : s));
            ico.push_back(static_cast<std::uint8_t>(s >= 256 ? 0 : s));
            ico.push_back(0);
            ico.push_back(0);
            put_le16(ico, 1);
            put_le16(ico, 32);
            put_le32(ico, static_cast<std::uint32_t>(images[i].size()));
            put_le32(ico, offset);
            offset += static_cast<std::uint32_t>(images[i].size());
        }
        for (const auto& im : images) ico.insert(ico.end(), im.begin(), im.end());
        ok = write(dir / "lapifors.ico", ico) && ok;
    }
    if (!ok) {
        std::fprintf(stderr, "lapifors_icons: cannot write to %s\n", dir.string().c_str());
        return 1;
    }
    return 0;
}
