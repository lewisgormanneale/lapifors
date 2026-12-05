// `lapifors import`: copy game data from a disc image or install.

#include "app/commands.h"

#include <cstdio>
#include <string>
#include <string_view>

#include "import/importer.h"
#include "platform/paths.h"

namespace lapifors {

namespace {

void print(std::string_view s) {
    std::printf("%.*s\n", static_cast<int>(s.size()), s.data());
}

int import_usage() {
    std::fprintf(stderr,
                 "usage: lapifors import <disc.cue | disc.bin | disc.iso | folder> [options]\n"
                 "\n"
                 "Reads Prisoner of Azkaban game data from your own disc image, a copy of\n"
                 "the disc's files, or an installed copy, and stores it for Lapifors.\n"
                 "\n"
                 "options:\n"
                 "  --dest DIR        where to store the game data (default: %s)\n"
                 "  --language CODE   en (default), nl or sv; nl and sv need the EU disc\n"
                 "  --force           replace an earlier import\n"
                 "  --list            describe the source without importing\n",
                 path_to_utf8(user_data_dir() / "hp3").c_str());
    return 1;
}

}  // namespace

int run_import(std::span<char*> args) {
    ImportOptions opts;
    opts.dest = user_data_dir() / "hp3";
    bool have_source = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        auto value = [&]() -> const char* { return i + 1 < args.size() ? args[++i] : nullptr; };
        if (a == "--dest") {
            const char* v = value();
            if (!v) return import_usage();
            opts.dest = path_from_utf8(v);
        } else if (a == "--language") {
            const char* v = value();
            if (!v) return import_usage();
            opts.language = v;
        } else if (a == "--force") {
            opts.force = true;
        } else if (a == "--list") {
            opts.list_only = true;
        } else if (a == "-h" || a == "--help") {
            return import_usage();
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "lapifors import: unknown option '%s'\n", args[i]);
            return import_usage();
        } else if (!have_source) {
            opts.source = path_from_utf8(a);
            have_source = true;
        } else {
            return import_usage();
        }
    }
    if (!have_source) return import_usage();

    std::string error;
    auto report = import_game(opts, print, error);
    if (!report) {
        std::fprintf(stderr, "lapifors import: %s\n", error.c_str());
        return 1;
    }

    std::string langs;
    for (const auto& l : report->languages_available) langs += (langs.empty() ? "" : ", ") + l;
    std::printf("source:    %s\n", report->source_kind.c_str());
    std::printf("edition:   %s\n", report->edition.c_str());
    if (!report->volume_id.empty()) std::printf("volume:    %s\n", report->volume_id.c_str());
    std::printf("languages: %s\n", langs.c_str());
    if (!opts.list_only) {
        std::printf("imported:  %zu files, %llu MB (skipped %zu executables and other files)\n",
                    report->files, static_cast<unsigned long long>(report->bytes / (1024 * 1024)),
                    report->skipped);
        std::printf("into:      %s\n", path_to_utf8(opts.dest).c_str());
    }
    for (const auto& w : report->warnings) std::printf("warning:   %s\n", w.c_str());
    return 0;
}

}  // namespace lapifors
