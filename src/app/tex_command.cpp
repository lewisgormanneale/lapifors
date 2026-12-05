// `lapifors tex`: list, check and export textures.

#include "app/commands.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <miniz.h>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/package.h"
#include "unreal/texture.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using namespace unreal;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors tex <package> [--out DIR] [--name NAME]\n"
                 "       lapifors tex --scan <folder>\n"
                 "\n"
                 "Lists the textures in a package. --out writes each one (or just NAME) as PNG.\n"
                 "--scan decodes every texture under a folder and reports any that fail.\n"
                 "Palettes stored in other packages are found in the game data folder that\n"
                 "holds the package.\n");
    return 1;
}

// Finds and caches packages by name for cross-package references.
class PackageSet {
public:
    explicit PackageSet(fs::path root) : root_(std::move(root)) {}

    const Package* get(const std::string& name) {
        std::string key = to_lower(name);
        if (auto it = cache_.find(key); it != cache_.end()) return it->second.get();
        std::unique_ptr<Package> pkg;
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(root_, ec);
             it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (it->is_regular_file() && iequals(path_to_utf8(it->path().stem()), name)) {
                std::string error;
                if (auto p = Package::open(it->path(), error)) pkg = std::make_unique<Package>(std::move(*p));
                break;
            }
        }
        return (cache_[key] = std::move(pkg)).get();
    }

private:
    fs::path root_;
    std::map<std::string, std::unique_ptr<Package>> cache_;
};

// Loads a texture's palette, following an import into another package if needed.
std::optional<std::vector<std::uint8_t>> palette_for(const Package& pkg, const TextureInfo& tex,
                                                     PackageSet& others, std::string& error) {
    if (tex.palette > 0) return read_palette(pkg, tex.palette, error);
    if (tex.palette < 0) {
        std::string path = pkg.object_path(tex.palette);  // Package.Group.Name
        auto dot = path.find('.');
        if (dot == std::string::npos) {
            error = "bad palette reference";
            return std::nullopt;
        }
        const Package* other = others.get(path.substr(0, dot));
        if (!other) {
            error = "palette package " + path.substr(0, dot) + " not found";
            return std::nullopt;
        }
        std::string object = path.substr(path.rfind('.') + 1);
        ObjectRef ref = other->find_export(object, "Palette");
        if (!ref) {
            error = "palette " + path + " not found";
            return std::nullopt;
        }
        return read_palette(*other, ref, error);
    }
    error = "texture has no palette";
    return std::nullopt;
}

std::optional<std::vector<std::uint8_t>> decode(const Package& pkg, const TextureInfo& tex,
                                                PackageSet& others, std::string& error) {
    std::optional<std::vector<std::uint8_t>> palette;
    if (tex.format == TextureFormat::P8) {
        palette = palette_for(pkg, tex, others, error);
        if (!palette) return std::nullopt;
    }
    return decode_rgba(tex, first_available_mip(tex), palette ? &*palette : nullptr, error);
}

std::string file_name_for(std::string_view object_path) {
    std::string out;
    for (char c : object_path) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '-' || c == '_';
        out += ok ? c : '_';
    }
    return out + ".png";
}

bool write_png(const fs::path& path, const std::vector<std::uint8_t>& rgba, int w, int h) {
    std::size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(rgba.data(), w, h, 4, &len);
    if (!png) return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(png), static_cast<std::streamsize>(len));
    mz_free(png);
    return static_cast<bool>(out);
}

fs::path data_root_for(const fs::path& package_path) {
    // <data>/<folder>/<Package.ext>: other packages live under <data>.
    return fs::absolute(package_path).parent_path().parent_path();
}

std::vector<ObjectRef> texture_refs(const Package& pkg) {
    std::vector<ObjectRef> refs;
    for (std::size_t i = 0; i < pkg.exports().size(); ++i) {
        if (pkg.export_class(pkg.exports()[i]) == "Texture") refs.push_back(static_cast<ObjectRef>(i + 1));
    }
    return refs;
}

int scan(const fs::path& dir) {
    PackageSet others(dir);
    std::error_code ec;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (ec) break;
        std::string ext = to_lower(path_to_utf8(it->path().extension()));
        if (it->is_regular_file() && (ext == ".utx" || ext == ".u" || ext == ".unr" || ext == ".usx" ||
                                      ext == ".ukx"))
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());

    std::map<std::string, int> formats;
    std::map<std::string, int> failures_by_reason;
    int mismatches = 0;
    std::map<std::string, std::pair<int, int>> colour_stats;  // format -> (checked, matched)
    std::size_t total = 0, failed = 0, no_data = 0, checked = 0, matched = 0;
    for (const auto& f : files) {
        std::string error;
        auto pkg = Package::open(f, error);
        if (!pkg) continue;
        for (ObjectRef ref : texture_refs(*pkg)) {
            ++total;
            auto tex = read_texture(*pkg, ref, error);
            std::optional<std::vector<std::uint8_t>> rgba;
            if (tex) {
                ++formats[texture_format_name(tex->format)];
                if (first_available_mip(*tex) == tex->mips.size() &&
                    std::all_of(tex->mips.begin(), tex->mips.end(),
                                [](const Mipmap& m) { return m.data.empty(); })) {
                    ++no_data;  // shipped without pixels (e.g. unused skybox faces)
                    continue;
                }
                rgba = decode(*pkg, *tex, others, error);
            }
            if (rgba && tex->has_average) {
                // Compare our decoded average colour with the one the editor stored.
                ++checked;
                std::uint64_t sum[3] = {};
                std::size_t n = rgba->size() / 4;
                for (std::size_t i = 0; i < n; ++i)
                    for (int c = 0; c < 3; ++c) sum[c] += (*rgba)[i * 4 + c];
                // MipZero is usually the true average, but for many compressed and RGBA8
                // textures it holds a quarter of it (alpha included, e.g. 63 for opaque),
                // and textures carried over from older packages store it with red and blue
                // swapped (and alpha 0). Accept any of these.
                int worst = 1000;
                for (int scale : {1, 4}) {
                    for (bool swap : {false, true}) {
                        int diff = 0;
                        for (int c = 0; c < 3; ++c) {
                            int mean = n ? static_cast<int>(sum[c] / n) : 0;
                            int src = swap ? 2 - c : c;
                            int expected = std::min(255, tex->average[src] * scale);
                            diff = std::max(diff, std::abs(mean - expected));
                        }
                        worst = std::min(worst, diff);
                    }
                }
                auto& stat = colour_stats[texture_format_name(tex->format)];
                ++stat.first;
                if (worst <= 12) {
                    ++matched;
                    ++stat.second;
                } else if (mismatches++ < 5) {
                    std::printf("COLOUR %s: %s average differs from MipZero by %d\n",
                                path_to_utf8(fs::relative(f, dir, ec)).c_str(),
                                pkg->object_path(ref).c_str(), worst);
                }
            }
            if (!rgba) {
                ++failed;
                if (failures_by_reason[error]++ < 3) {
                    std::printf("FAIL  %s: %s: %s\n", path_to_utf8(fs::relative(f, dir, ec)).c_str(),
                                pkg->object_path(ref).c_str(), error.c_str());
                }
            }
        }
    }
    std::printf("textures:  %zu decoded, %zu failed, %zu ship without pixel data\n",
                total - failed - no_data, failed, no_data);
    std::printf("colours:   %zu of %zu match their stored average colour (MipZero)\n", matched, checked);
    for (const auto& [fmt, n] : formats) {
        auto st = colour_stats[fmt];
        std::printf("format:    %-6s x %-5d colour matches %d of %d\n", fmt.c_str(), n, st.second, st.first);
    }
    for (const auto& [why, n] : failures_by_reason) std::printf("failure:   %s x %d\n", why.c_str(), n);
    return failed == 0 ? 0 : 1;
}

}  // namespace

int run_tex(std::span<char*> args) {
    std::string file, only;
    fs::path out_dir;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (a == "--scan") {
            if (i + 1 >= args.size()) return usage();
            return scan(path_from_utf8(args[i + 1]));
        } else if (a == "--out" && i + 1 < args.size()) {
            out_dir = path_from_utf8(args[++i]);
        } else if (a == "--name" && i + 1 < args.size()) {
            only = args[++i];
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return usage();
        }
    }
    if (file.empty()) return usage();

    fs::path path = path_from_utf8(file);
    std::string error;
    auto pkg = Package::open(path, error);
    if (!pkg) {
        std::fprintf(stderr, "lapifors tex: %s: %s\n", file.c_str(), error.c_str());
        return 1;
    }
    if (!out_dir.empty()) {
        if (is_inside_lapifors_repo(out_dir)) {
            std::fprintf(stderr,
                         "lapifors tex: refusing to write game textures inside the Lapifors source "
                         "folder; choose an --out folder outside the repository\n");
            return 1;
        }
        std::error_code ec;
        fs::create_directories(out_dir, ec);
    }

    PackageSet others(data_root_for(path));
    int failures = 0, matched = 0;
    for (ObjectRef ref : texture_refs(*pkg)) {
        std::string name = pkg->object_path(ref);
        if (!only.empty() && !iequals(name, only) && !iequals(pkg->object_name(ref), only)) continue;
        ++matched;
        auto tex = read_texture(*pkg, ref, error);
        if (!tex) {
            std::printf("%-48s error: %s\n", name.c_str(), error.c_str());
            ++failures;
            continue;
        }
        std::printf("%-48s %-6s %4dx%-4d mips %zu%s\n", name.c_str(), texture_format_name(tex->format),
                    tex->width, tex->height, tex->mips.size(), tex->masked ? " masked" : "");
        if (out_dir.empty()) continue;
        auto rgba = decode(*pkg, *tex, others, error);
        if (!rgba || !write_png(out_dir / file_name_for(name), *rgba,
                                tex->mips[first_available_mip(*tex)].width,
                                tex->mips[first_available_mip(*tex)].height)) {
            std::printf("  could not export: %s\n", rgba ? "write failed" : error.c_str());
            ++failures;
        }
    }
    if (!only.empty() && matched == 0) {
        std::fprintf(stderr, "lapifors tex: no texture named %s\n", only.c_str());
        return 1;
    }
    return failures == 0 ? 0 : 1;
}

}  // namespace lapifors
