// Lapifors command-line entry point.
//
// Every tool ships as a subcommand of this one binary: the game itself,
// the importer, and the debugging tools (package inspector, asset viewer).

#include <lapifors/version.h>

#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "import/importer.h"
#include "platform/paths.h"

namespace {

struct Command {
    std::string_view name;
    std::string_view summary;
    int (*run)(std::span<char*> args);
};

int run_version(std::span<char*>) {
    std::printf("lapifors %s\n", lapifors::kVersion);
    return 0;
}

int not_yet(std::string_view what) {
    std::fprintf(stderr, "lapifors: '%.*s' is not implemented yet\n",
                 static_cast<int>(what.size()), what.data());
    return 2;
}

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
                 lapifors::path_to_utf8(lapifors::user_data_dir() / "hp3").c_str());
    return 1;
}

int run_import(std::span<char*> args) {
    lapifors::ImportOptions opts;
    opts.dest = lapifors::user_data_dir() / "hp3";
    bool have_source = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        auto value = [&]() -> const char* { return i + 1 < args.size() ? args[++i] : nullptr; };
        if (a == "--dest") {
            const char* v = value();
            if (!v) return import_usage();
            opts.dest = lapifors::path_from_utf8(v);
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
            opts.source = lapifors::path_from_utf8(a);
            have_source = true;
        } else {
            return import_usage();
        }
    }
    if (!have_source) return import_usage();

    std::string error;
    auto report = lapifors::import_game(opts, print, error);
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
        std::printf("into:      %s\n", lapifors::path_to_utf8(opts.dest).c_str());
    }
    for (const auto& w : report->warnings) std::printf("warning:   %s\n", w.c_str());
    return 0;
}
int run_pkg(std::span<char*>) { return not_yet("pkg"); }

constexpr Command kCommands[] = {
    {"version", "Print the Lapifors version", run_version},
    {"import", "Import game data from a disc image or install folder", run_import},
    {"pkg", "Inspect an Unreal package (.u, .unr, .utx, ...)", run_pkg},
};

void print_usage() {
    std::printf("usage: lapifors <command> [args]\n\ncommands:\n");
    for (const auto& c : kCommands) {
        std::printf("  %-10.*s %.*s\n",
                    static_cast<int>(c.name.size()), c.name.data(),
                    static_cast<int>(c.summary.size()), c.summary.data());
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::span<char*> args(argv, static_cast<std::size_t>(argc));
    if (args.size() < 2) {
        print_usage();
        return 1;
    }

    std::string_view name = args[1];
    if (name == "--version" || name == "-v") name = "version";
    if (name == "--help" || name == "-h" || name == "help") {
        print_usage();
        return 0;
    }

    for (const auto& c : kCommands) {
        if (c.name == name) return c.run(args.subspan(2));
    }

    std::fprintf(stderr, "lapifors: unknown command '%.*s'\n\n",
                 static_cast<int>(name.size()), name.data());
    print_usage();
    return 1;
}
