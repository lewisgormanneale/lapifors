// `lapifors script`: read and check the compiled UnrealScript in packages.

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
#include "unreal/script.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using namespace unreal;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors script <package.u> [--verbose]\n"
                 "       lapifors script --scan <folder>\n"
                 "\n"
                 "Reads every class, state, function (with its bytecode), property, constant\n"
                 "and enum in a script package and reports any that do not parse exactly.\n");
    return 1;
}

struct Tally {
    std::map<std::string, std::size_t> ok, failed;
    std::size_t statements = 0, bytecode = 0;
    std::map<std::string, std::size_t> errors;
    std::vector<std::string> examples;
};

bool is_property(std::string_view cls) {
    return cls.size() > 8 && cls.substr(cls.size() - 8) == "Property";
}

void check(const Package& pkg, Tally& t, bool verbose) {
    for (std::size_t i = 0; i < pkg.exports().size(); ++i) {
        const auto ref = static_cast<ObjectRef>(i + 1);
        const std::string cls = pkg.export_class(pkg.exports()[i]);
        std::string error;
        bool ok = true;
        bool known = true;
        if (cls == "Function") {
            auto f = read_script_function(pkg, ref, error);
            ok = f.has_value();
            if (f) t.statements += f->code.size(), t.bytecode += f->script_size;
        } else if (cls == "Struct") {
            ok = read_script_struct(pkg, ref, error).has_value();
        } else if (cls == "State") {
            auto s = read_script_state(pkg, ref, error);
            ok = s.has_value();
            if (s) t.statements += s->code.size(), t.bytecode += s->script_size;
        } else if (cls == "Class") {
            auto c = read_script_class(pkg, ref, error);
            ok = c.has_value();
            if (c) t.statements += c->code.size(), t.bytecode += c->script_size;
        } else if (is_property(cls)) {
            ok = read_script_property(pkg, ref, error).has_value();
        } else if (cls == "Const") {
            ok = read_script_const(pkg, ref, error).has_value();
        } else if (cls == "Enum") {
            ok = read_script_enum(pkg, ref, error).has_value();
        } else if (cls == "TextBuffer") {
            ok = read_text_buffer(pkg, ref, error).has_value();
        } else {
            known = false;
        }
        if (!known) continue;
        (ok ? t.ok : t.failed)[cls]++;
        if (!ok) {
            // Group by message without the offsets in it.
            std::string key = cls + ": " + error.substr(0, error.find(" at "));
            if (t.errors[key]++ < 2 || verbose)
                t.examples.push_back(pkg.name_of_package() + "." + pkg.object_path(ref) + " (" + cls + "): " + error);
        }
    }
}

void report(const Tally& t) {
    std::vector<std::string> classes;
    for (const auto& [c, n] : t.ok) classes.push_back(c);
    for (const auto& [c, n] : t.failed)
        if (!t.ok.count(c)) classes.push_back(c);
    for (const auto& c : classes) {
        auto f = t.failed.find(c);
        std::printf("%-22s %6zu read", c.c_str(), t.ok.count(c) ? t.ok.at(c) : 0);
        if (f != t.failed.end()) std::printf(", %zu failed", f->second);
        std::printf("\n");
    }
    std::printf("bytecode:  %zu statements, %zu bytes\n", t.statements, t.bytecode);
    if (!t.errors.empty()) {
        std::printf("\nfailures by kind:\n");
        std::vector<std::pair<std::size_t, std::string>> e;
        for (const auto& [k, n] : t.errors) e.emplace_back(n, k);
        std::sort(e.rbegin(), e.rend());
        for (const auto& [n, k] : e) std::printf("  %6zu  %s\n", n, k.c_str());
        std::printf("\nexamples:\n");
        for (std::size_t i = 0; i < t.examples.size() && i < 40; ++i) std::printf("  %s\n", t.examples[i].c_str());
    }
}

}  // namespace

int run_script(std::span<char*> args) {
    std::string file;
    fs::path scan_dir;
    bool verbose = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (a == "--scan" && i + 1 < args.size()) {
            scan_dir = path_from_utf8(args[++i]);
        } else if (a == "--verbose") {
            verbose = true;
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return usage();
        }
    }
    if (file.empty() == scan_dir.empty()) return usage();
    std::vector<fs::path> files;
    if (!file.empty()) {
        files.push_back(path_from_utf8(file));
    } else {
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(scan_dir, ec); it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (ec) break;
            if (it->is_regular_file() && to_lower(path_to_utf8(it->path().extension())) == ".u") files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
    }
    Tally t;
    for (const auto& f : files) {
        std::string error;
        auto pkg = Package::open(f, error);
        if (!pkg) {
            std::printf("FAIL  %s: %s\n", path_to_utf8(f).c_str(), error.c_str());
            t.failed["package"]++;
            continue;
        }
        check(*pkg, t, verbose);
    }
    std::printf("packages:  %zu\n", files.size());
    report(t);
    std::size_t failed = 0;
    for (const auto& [c, n] : t.failed) failed += n;
    return failed == 0 ? 0 : 1;
}

}  // namespace lapifors
