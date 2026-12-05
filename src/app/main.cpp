// Lapifors command-line entry point.
//
// Every tool ships as a subcommand of this one binary: the game itself,
// the importer, and the debugging tools (package inspector, asset viewer).

#include <lapifors/version.h>

#include <cstdio>
#include <span>
#include <string_view>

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

int run_import(std::span<char*>) { return not_yet("import"); }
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
