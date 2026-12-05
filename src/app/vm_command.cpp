// `lapifors vm`: link the game's script classes and run script functions.

#include "app/commands.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/model.h"
#include "unreal/package.h"
#include "vm/decompile.h"
#include "vm/natives.h"
#include "vm/runtime.h"
#include "vm/world.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors vm <system folder> --link-all\n"
                 "       lapifors vm <system folder> --call Package.Class.Function [ARG...]\n"
                 "       lapifors vm <system folder> --map MAP.unr [--seconds S] [--dump CLASS]\n"
                 "       lapifors vm <system folder> --decompile Package[.Class[.Function|.State]]\n"
                 "\n"
                 "--link-all links every script class (properties, functions, states and\n"
                 "default properties) and reports any that fail.\n"
                 "--call runs a function on the class's default object; each ARG is passed\n"
                 "as an int, float or string to match the parameter.\n"
                 "--map loads a map's actors, starts play and runs S seconds of game time,\n"
                 "then lists the native functions the scripts needed that are not\n"
                 "implemented yet. --dump prints the actors of a class afterwards.\n"
                 "--decompile prints a class, function or state's compiled script as text.\n");
    return 1;
}

vm::Value parse_arg(const vm::Property& p, const std::string& text) {
    vm::Value v = p.default_value();
    switch (p.kind) {
        case vm::PropKind::Byte: case vm::PropKind::Int: v.i = std::atoi(text.c_str()); break;
        case vm::PropKind::Bool: v.i = iequals(text, "true") || text == "1"; break;
        case vm::PropKind::Float: v.f = static_cast<float>(std::atof(text.c_str())); break;
        case vm::PropKind::Name: v.i = vm::intern(text); break;
        default: v.s = text; v.type = vm::ValueType::String; break;
    }
    return v;
}

// Prints the properties of `o` that differ from its class defaults, and the
// same for objects it refers to that live inside it (scripted actions...).
void dump_object(vm::Runtime& rt, const vm::Object* o, int depth) {
    if (!o || !o->cls || depth > 2) return;
    const std::string indent(static_cast<std::size_t>(depth) * 4, ' ');
    std::printf("%s%s\n", indent.c_str(), rt.describe(vm::Value::object(const_cast<vm::Object*>(o))).c_str());
    const vm::Object* defaults = o->cls->defaults;
    std::vector<const vm::Object*> inner;
    for (const vm::Property* p : o->cls->properties) {
        for (int i = 0; i < p->array_dim; ++i) {
            const auto slot = static_cast<std::size_t>(p->slot + i);
            if (slot >= o->props.size()) continue;
            const vm::Value& v = o->props[slot];
            const std::string text = rt.describe(v);
            if (defaults && slot < defaults->props.size() && rt.describe(defaults->props[slot]) == text) continue;
            std::string name = vm::name_text(p->name);
            if (p->array_dim > 1) name += "[" + std::to_string(i) + "]";
            std::printf("%s    %s = %s\n", indent.c_str(), name.c_str(), text.substr(0, 300).c_str());
            auto note = [&](const vm::Value& x) {
                // Objects that are not actors (scripted actions, materials...) are shown inline.
                static vm::Class* actor = rt.find_class("Engine", "Actor");
                if (x.type == vm::ValueType::Object && x.o && x.o != o && !x.o->as_class && x.o->cls && !x.o->is_a(actor) &&
                    (!x.o->source || x.o->source.pkg == o->source.pkg))
                    inner.push_back(x.o);
            };
            note(v);
            for (const auto& e : v.elems) note(e);
        }
    }
    for (const vm::Object* x : inner) dump_object(rt, x, depth + 1);
}

}  // namespace

int run_vm(std::span<char*> args) {
    if (args.empty()) return usage();
    const fs::path system = path_from_utf8(args[0]);
    vm::Runtime rt(system);
    std::size_t messages = 0;
    rt.log = [&](const std::string& m) {
        if (++messages <= 200) std::printf("log: %s\n", m.c_str());
    };
    vm::register_core_natives(rt);
    if (args.size() >= 2 && std::string_view(args[1]) == "--link-all") {
        std::vector<fs::path> files;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(system, ec))
            if (e.is_regular_file() && to_lower(path_to_utf8(e.path().extension())) == ".u") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        std::size_t failed = 0;
        for (const auto& f : files) {
            const std::string pkg_name = path_to_utf8(f.stem());
            const unreal::Package* pkg = rt.packages().get(pkg_name);
            if (!pkg) continue;
            for (std::size_t i = 0; i < pkg->exports().size(); ++i) {
                if (pkg->exports()[i].class_ref != 0) continue;
                const std::string cls = pkg->object_name(static_cast<unreal::ObjectRef>(i + 1));
                try {
                    if (!rt.find_class(pkg_name, cls)) throw std::runtime_error("not found");
                } catch (const std::exception& e) {
                    if (++failed <= 20) std::printf("FAIL  %s.%s: %s\n", pkg_name.c_str(), cls.c_str(), e.what());
                }
            }
        }
        const auto s = rt.stats();
        std::printf("linked:    %zu classes, %zu structs, %zu states, %zu functions; %zu objects\n", s.classes, s.structs,
                    s.states, s.functions, s.objects);
        std::printf("failed:    %zu\n", failed);
        return failed == 0 ? 0 : 1;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--map") {
        vm::register_engine_natives(rt);
        vm::World world(rt);
        float seconds = 0;
        std::string dump;
        for (std::size_t i = 3; i + 1 < args.size(); i += 2) {
            if (std::string_view(args[i]) == "--seconds") seconds = static_cast<float>(std::atof(args[i + 1]));
            else if (std::string_view(args[i]) == "--dump") dump = args[i + 1];
            else return usage();
        }
        std::string error;
        try {
            if (!world.load_map(path_from_utf8(args[2]), error)) {
                std::fprintf(stderr, "lapifors vm: %s\n", error.c_str());
                return 1;
            }
            std::printf("loaded:    %s, %zu actors, game %s\n", world.map_name.c_str(), world.actors.size(),
                        world.game && world.game->cls ? world.game->cls->path.c_str() : "none");
            const float dt = 1.0f / 30;
            for (float t = 0; t < seconds; t += dt) world.tick(dt);
            for (vm::Object* a : world.actors)
                if (!dump.empty() && a->cls && iequals(vm::name_text(a->cls->name), dump)) dump_object(rt, a, 0);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
            return 1;
        }
        std::printf("ran:       %.1f seconds, %zu actors now\n", rt.time, world.actors.size());
        const auto missing = rt.missing_natives();
        std::printf("missing natives: %zu\n", missing.size());
        for (std::size_t i = 0; i < missing.size() && i < 40; ++i)
            std::printf("  %6zu  %s\n", missing[i].second, missing[i].first.c_str());
        return 0;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--call") {
        std::string target = args[2];
        const auto last = target.rfind('.');
        if (last == std::string::npos) return usage();
        const std::string cls_name = target.substr(0, last), fn_name = target.substr(last + 1);
        vm::Class* cls = nullptr;
        try {
            cls = rt.find_class(cls_name);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
            return 1;
        }
        if (!cls) {
            std::fprintf(stderr, "lapifors vm: no class %s\n", cls_name.c_str());
            return 1;
        }
        vm::Function* fn = rt.find_function(cls->defaults, vm::intern(fn_name));
        if (!fn) {
            std::fprintf(stderr, "lapifors vm: %s has no function %s\n", cls_name.c_str(), fn_name.c_str());
            return 1;
        }
        std::vector<vm::Value> values;
        for (std::size_t i = 3; i < args.size() && i - 3 < fn->params.size(); ++i)
            values.push_back(parse_arg(*fn->params[i - 3], args[i]));
        try {
            vm::Value r = rt.call(cls->defaults, fn, values);
            std::printf("result:    %s\n", rt.describe(r).c_str());
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
            return 1;
        }
        return 0;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--decompile") {
        const std::string target = args[2];
        try {
            if (target.find('.') == std::string::npos) {
                // A whole package: every class in it.
                const unreal::Package* pkg = rt.packages().get(target);
                if (!pkg) {
                    std::fprintf(stderr, "lapifors vm: no package %s\n", target.c_str());
                    return 1;
                }
                for (std::size_t i = 0; i < pkg->exports().size(); ++i) {
                    if (pkg->exports()[i].class_ref != 0) continue;
                    const std::string name = pkg->object_name(static_cast<unreal::ObjectRef>(i + 1));
                    if (vm::Class* cls = rt.find_class(target, name))
                        std::fputs((vm::decompile_class(rt, *cls) + "\n").c_str(), stdout);
                }
                return 0;
            }
            if (vm::Class* cls = rt.find_class(target)) {
                std::fputs(vm::decompile_class(rt, *cls).c_str(), stdout);
                return 0;
            }
            const auto last = target.rfind('.');
            if (last == std::string::npos) return usage();
            vm::Class* cls = rt.find_class(target.substr(0, last));
            if (!cls) {
                std::fprintf(stderr, "lapifors vm: no class %s\n", target.substr(0, last).c_str());
                return 1;
            }
            const vm::NameId name = vm::intern(target.substr(last + 1));
            if (vm::State* st = cls->find_state(name)) {
                std::fputs(vm::decompile(rt, *st).c_str(), stdout);
                for (const auto& [n, f] : st->functions) std::fputs(("\n" + vm::decompile(rt, *f)).c_str(), stdout);
                return 0;
            }
            if (vm::Function* fn = cls->find_function(name)) {
                std::fputs(vm::decompile(rt, *fn).c_str(), stdout);
                return 0;
            }
            std::fprintf(stderr, "lapifors vm: %s not found\n", target.c_str());
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
        }
        return 1;
    }
    return usage();
}

}  // namespace lapifors
