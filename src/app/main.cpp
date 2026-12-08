// Lapifors command-line entry point.
//
// Every tool ships as a subcommand of this one binary: the game itself,
// the importer, and the debugging tools (package inspector, asset viewer).

#include <lapifors/version.h>

#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "app/commands.h"
#include "platform/paths.h"
#ifdef LAPIFORS_HAVE_VIEWER
#include "launcher/launcher.h"
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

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

constexpr Command kCommands[] = {
    {"version", "Print the Lapifors version", run_version},
    {"import", "Import game data from a disc image or install folder", lapifors::run_import},
    {"pkg", "Inspect Unreal packages (.u, .unr, .utx, ...)", lapifors::run_pkg},
    {"tex", "List, check and export textures", lapifors::run_tex},
    {"mesh", "List, check and export static and skeletal meshes", lapifors::run_mesh},
    {"anim", "List skeletal animations", lapifors::run_anim},
    {"level", "Read, check and export a map's level geometry", lapifors::run_level},
    {"sound", "List, check and export sounds", lapifors::run_sound},
    {"movie", "Play a Bink movie and save its frames or sound", lapifors::run_movie},
    {"script", "Read and check compiled UnrealScript", lapifors::run_script},
    {"vm", "Link script classes and run script functions", lapifors::run_vm},
#ifdef LAPIFORS_HAVE_VIEWER
    {"view", "Browse a package's textures in a window", lapifors::run_view},
    {"fly", "Fly through a map in a window", lapifors::run_fly},
    {"run", "Play the game in a window", lapifors::run_run},
    {"launcher", "Open the launcher (what 'lapifors' alone does)", lapifors::run_launcher},
#endif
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
#ifdef LAPIFORS_HAVE_VIEWER
        // Started with no command (double-clicked, say): open the launcher.
#ifdef _WIN32
        // Double-clicked in Explorer, the console window is ours alone: close it.
        DWORD procs[2];
        if (GetConsoleProcessList(procs, 2) == 1) FreeConsole();
#endif
        return lapifors::run_launcher({});
#endif
        print_usage();
        std::printf("\nTo play, import your game first:\n  lapifors import <disc image (.cue/.iso) or game folder>\n"
                    "then start 'lapifors' (or 'lapifors run').\n");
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
