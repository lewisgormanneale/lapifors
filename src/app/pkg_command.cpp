// `lapifors pkg`: inspect Unreal packages.

#include "app/commands.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/package.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using unreal::Package;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors pkg <package> [--names] [--imports] [--exports]\n"
                 "       lapifors pkg --scan <folder>\n"
                 "\n"
                 "Shows what is inside an Unreal package (.u, .unr, .utx, .usx, .ukx, .uax, ...).\n"
                 "--scan reads every package under a folder and checks each one is consistent.\n");
    return 1;
}

bool is_package_file(const fs::path& p) {
    static const char* kExts[] = {".u", ".unr", ".utx", ".usx", ".ukx", ".uax", ".umx", ".uvx"};
    std::string ext = to_lower(path_to_utf8(p.extension()));
    return std::any_of(std::begin(kExts), std::end(kExts), [&](const char* e) { return ext == e; });
}

std::vector<std::pair<std::string, int>> class_counts(const Package& pkg) {
    std::map<std::string, int> counts;
    for (const auto& e : pkg.exports()) ++counts[pkg.export_class(e)];
    std::vector<std::pair<std::string, int>> sorted(counts.begin(), counts.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    return sorted;
}

void print_summary(const Package& pkg) {
    const auto& h = pkg.header();
    std::printf("version:   %u (licensee %u)\n", h.file_version, h.licensee_version);
    std::printf("flags:     0x%08x\n", h.package_flags);
    std::printf("guid:      ");
    for (auto b : h.guid) std::printf("%02x", b);
    std::printf("\nnames:     %zu\nimports:   %zu\nexports:   %zu\n", pkg.names().size(),
                pkg.imports().size(), pkg.exports().size());
    std::printf("\nexports by class:\n");
    for (const auto& [cls, n] : class_counts(pkg)) std::printf("  %6d  %s\n", n, cls.c_str());
}

int scan(const fs::path& dir) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (ec) break;
        if (it->is_regular_file() && is_package_file(it->path())) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        std::fprintf(stderr, "lapifors pkg: no packages found under %s\n", path_to_utf8(dir).c_str());
        return 1;
    }

    std::map<std::pair<int, int>, int> versions;
    std::map<std::string, int> classes;
    std::size_t exports = 0, failed = 0;
    for (const auto& f : files) {
        std::string error;
        std::string rel = path_to_utf8(fs::relative(f, dir, ec));
        auto pkg = Package::open(f, error);
        if (!pkg) {
            std::printf("FAIL  %s: %s\n", rel.c_str(), error.c_str());
            ++failed;
            continue;
        }
        auto problems = pkg->validate();
        if (!problems.empty()) {
            std::printf("FAIL  %s: %s\n", rel.c_str(), problems.front().c_str());
            ++failed;
            continue;
        }
        ++versions[{pkg->header().file_version, pkg->header().licensee_version}];
        exports += pkg->exports().size();
        for (const auto& [cls, n] : class_counts(*pkg)) classes[cls] += n;
    }

    std::printf("packages:  %zu read, %zu failed\n", files.size() - failed, failed);
    for (const auto& [v, n] : versions)
        std::printf("version:   %d (licensee %d) x %d\n", v.first, v.second, n);
    std::printf("exports:   %zu\n\nmost common export classes:\n", exports);
    std::vector<std::pair<std::string, int>> sorted(classes.begin(), classes.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    for (std::size_t i = 0; i < sorted.size() && i < 25; ++i)
        std::printf("  %7d  %s\n", sorted[i].second, sorted[i].first.c_str());
    std::printf("  (%zu classes in total)\n", sorted.size());
    return failed == 0 ? 0 : 1;
}

}  // namespace

int run_pkg(std::span<char*> args) {
    bool names = false, imports = false, exports = false;
    std::string file;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (a == "--scan") {
            if (i + 1 >= args.size()) return usage();
            return scan(path_from_utf8(args[i + 1]));
        } else if (a == "--names") {
            names = true;
        } else if (a == "--imports") {
            imports = true;
        } else if (a == "--exports") {
            exports = true;
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return usage();
        }
    }
    if (file.empty()) return usage();

    std::string error;
    auto pkg = Package::open(path_from_utf8(file), error);
    if (!pkg) {
        std::fprintf(stderr, "lapifors pkg: %s: %s\n", file.c_str(), error.c_str());
        return 1;
    }

    if (!names && !imports && !exports) print_summary(*pkg);
    if (names) {
        for (std::size_t i = 0; i < pkg->names().size(); ++i)
            std::printf("%6zu  %08x  %s\n", i, pkg->names()[i].flags, pkg->names()[i].text.c_str());
    }
    if (imports) {
        for (std::size_t i = 0; i < pkg->imports().size(); ++i) {
            const auto& im = pkg->imports()[i];
            auto ref = -static_cast<unreal::ObjectRef>(i) - 1;
            std::printf("%6zu  %s.%s  %s\n", i, pkg->name(im.class_package).c_str(),
                        pkg->name(im.class_name).c_str(), pkg->object_path(ref).c_str());
        }
    }
    if (exports) {
        for (std::size_t i = 0; i < pkg->exports().size(); ++i) {
            const auto& ex = pkg->exports()[i];
            auto ref = static_cast<unreal::ObjectRef>(i) + 1;
            std::printf("%6zu  %-20s %-50s size %-8d offset %d\n", i, pkg->export_class(ex).c_str(),
                        pkg->object_path(ref).c_str(), ex.serial_size, ex.serial_offset);
        }
    }

    auto problems = pkg->validate();
    for (const auto& p : problems) std::fprintf(stderr, "problem: %s\n", p.c_str());
    return problems.empty() ? 0 : 1;
}

}  // namespace lapifors
