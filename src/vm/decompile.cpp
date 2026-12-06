#include "vm/decompile.h"

#include <algorithm>
#include <cstdio>

namespace lapifors::vm {

namespace {

using unreal::Expr;

constexpr std::uint32_t kFuncPreOperator = 0x10;

const char* kind_text(PropKind k) {
    switch (k) {
        case PropKind::Byte: return "byte";
        case PropKind::Int: return "int";
        case PropKind::Bool: return "bool";
        case PropKind::Float: return "float";
        case PropKind::Object: return "object";
        case PropKind::Class: return "class";
        case PropKind::Name: return "name";
        case PropKind::String: return "string";
        case PropKind::Struct: return "struct";
        case PropKind::Array: return "array";
        case PropKind::Delegate: return "delegate";
        case PropKind::Map: return "map";
        case PropKind::FixedArray: return "fixedarray";
        case PropKind::Pointer: return "pointer";
    }
    return "?";
}

std::string hex(std::uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%x", v);
    return b;
}

std::string quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (c == '\n') {
            out += "\\n";
            continue;
        }
        out += c;
    }
    return out + "\"";
}

std::string float_text(float f) {
    char b[32];
    std::snprintf(b, sizeof b, "%g", static_cast<double>(f));
    std::string s = b;
    if (s.find_first_of(".einf") == std::string::npos) s += ".0";
    return s;
}

// The target type of a primitive cast token.
std::string cast_name(int t) {
    static const char* const names[] = {
        "vector", "int", "bool", "float", "byte", "bool", "float", "byte", "int", "float",  // 0x39-0x42
        "byte", "int", "bool", "cast0x46", "bool", "bool", "byte", "int", "bool", "float",  // 0x43-0x4C
        "vector", "rotator", "bool", "rotator", "bool", "string", "string", "string", "string", "string",  // 0x4D-0x56
        "string", "string", "string", "name"};  // 0x57-0x5A
    if (t >= 0x39 && t <= 0x5A) return names[t - 0x39];
    return "cast" + hex(static_cast<std::uint32_t>(t));
}

class Printer {
public:
    Printer(Runtime& rt, const Struct& s) : rt_(rt), s_(s), pkg_(*s.package) {}

    std::string variable(const Expr& e) {
        if (Property* p = rt_.property(pkg_, e.object)) return name_text(p->name);
        return pkg_.object_name(e.object);
    }

    std::string args(const std::vector<Expr>& a) {
        std::string out;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (i) out += ", ";
            out += a[i].token == 0x0B ? "" : expr(a[i]);
        }
        return out;
    }

    std::string call(const Function* fn, const std::string& name, const std::vector<Expr>& a) {
        if (fn && fn->is(kFuncOperator) && !fn->friendly_name.empty()) {
            const std::string& op = fn->friendly_name;
            if (a.size() == 2) return "(" + expr(a[0]) + " " + op + " " + expr(a[1]) + ")";
            if (a.size() == 1) return (fn->function_flags & kFuncPreOperator) ? op + expr(a[0]) : expr(a[0]) + op;
        }
        return name + "(" + args(a) + ")";
    }

    std::string expr(const Expr& e) {
        if (e.native >= 0) {
            const Function* fn = rt_.native_function(e.native);
            return call(fn, fn ? name_text(fn->name) : "native" + std::to_string(e.native), e.args);
        }
        switch (e.token) {
            case 0x00: case 0x01: return variable(e);
            case 0x02: return "default." + variable(e);
            case 0x04: return "return " + expr(e.args[0]);
            case 0x05: return "switch (" + expr(e.args[0]) + ")";
            case 0x06: return "goto " + hex(static_cast<std::uint32_t>(e.i));
            case 0x07: return "if (!" + expr(e.args[0]) + ") goto " + hex(static_cast<std::uint32_t>(e.i));
            case 0x08: return "stop";
            case 0x09: return "assert(" + expr(e.args[0]) + ")";
            case 0x0A: return e.i == 0xFFFF ? "default:" : "case " + expr(e.args[0]) + ": (next " + hex(static_cast<std::uint32_t>(e.i)) + ")";
            case 0x0B: return "";
            case 0x0C: {
                std::string out = "labels:";
                for (const auto& [n, off] : e.labels)
                    if (pkg_.name(n) != "None") out += " " + pkg_.name(n) + "=" + hex(off);
                return out;
            }
            case 0x0D: return "goto " + expr(e.args[0]);
            case 0x0E: return expr(e.args[0]);
            case 0x0F: case 0x14: case 0x45: return expr(e.args[0]) + " = " + expr(e.args[1]);
            case 0x10: case 0x1A: return expr(e.args[1]) + "[" + expr(e.args[0]) + "]";
            case 0x11: {
                std::string out = "new";
                if (e.args[0].token != 0x0B || e.args[1].token != 0x0B)
                    out += "(" + expr(e.args[0]) + (e.args[1].token != 0x0B ? ", " + expr(e.args[1]) : "") + ")";
                return out + " " + expr(e.args[3]);
            }
            case 0x12: return expr(e.args[0]) + ".static." + expr(e.args[1]);
            case 0x13: return "class<" + pkg_.object_name(e.object) + ">(" + expr(e.args[0]) + ")";
            case 0x15: case 0x16: return "";
            case 0x17: return "self";
            case 0x18: return expr(e.args[0]);
            case 0x19: return expr(e.args[0]) + "." + expr(e.args[1]);
            case 0x1B: case 0x38: {
                const std::string& n = pkg_.name(e.name);
                return (e.token == 0x38 ? "global." : "") + n + "(" + args(e.args) + ")";
            }
            case 0x1C: {
                const Struct* target = rt_.field(pkg_, e.object);
                const auto* fn = dynamic_cast<const Function*>(target);
                std::string n = pkg_.object_name(e.object);
                // A final call to a super class's version reads as super.Name().
                if (fn && fn->owner && s_.path.rfind(name_text(fn->owner->name) + ".", 0) != 0 && !fn->is(kFuncOperator)) {
                    const auto* self_fn = dynamic_cast<const Function*>(&s_);
                    if (self_fn && self_fn->name == fn->name) n = "super(" + name_text(fn->owner->name) + ")." + n;
                }
                return call(fn, n, e.args);
            }
            case 0x1D: case 0x2C: return std::to_string(e.i);
            case 0x1E: return float_text(e.f[0]);
            case 0x1F: case 0x34: return quote(e.str);
            case 0x20: return pkg_.object_path(e.object);
            case 0x21: return "'" + pkg_.name(e.name) + "'";
            case 0x22: return "rot(" + std::to_string(e.r[0]) + "," + std::to_string(e.r[1]) + "," + std::to_string(e.r[2]) + ")";
            case 0x23: return "vect(" + float_text(e.f[0]) + "," + float_text(e.f[1]) + "," + float_text(e.f[2]) + ")";
            case 0x24: return std::to_string(e.i);
            case 0x25: return "0";
            case 0x26: return "1";
            case 0x27: return "true";
            case 0x28: return "false";
            case 0x29: return "native " + variable(e);
            case 0x2A: return "None";
            case 0x2D: return expr(e.args[0]);
            case 0x2E: return pkg_.object_name(e.object) + "(" + expr(e.args[0]) + ")";
            case 0x2F: return "foreach " + expr(e.args[0]) + " (end " + hex(static_cast<std::uint32_t>(e.i)) + ")";
            case 0x30: return "iterator pop";
            case 0x31: return "iterator next";
            case 0x32: return "(" + expr(e.args[0]) + " == " + expr(e.args[1]) + ")";
            case 0x33: return "(" + expr(e.args[0]) + " != " + expr(e.args[1]) + ")";
            case 0x36: return expr(e.args[0]) + "." + variable(e);
            case 0x37: return expr(e.args[0]) + ".Length";
            case 0x39: return cast_name(e.i) + "(" + expr(e.args[0]) + ")";
            case 0x40: return expr(e.args[0]) + ".Insert(" + expr(e.args[1]) + ", " + expr(e.args[2]) + ")";
            case 0x41: return expr(e.args[0]) + ".Remove(" + expr(e.args[1]) + ", " + expr(e.args[2]) + ")";
            case 0x43: return variable(e) + "(" + args(e.args) + ")";
            case 0x44: return "delegate " + pkg_.name(e.name);
            default: return "<token " + hex(e.token) + ">";
        }
    }

private:
    Runtime& rt_;
    const Struct& s_;
    const unreal::Package& pkg_;
};

std::string flags_text(std::uint32_t f) {
    std::string out;
    if (f & kFuncStatic) out += "static ";
    if (f & kFuncFinal) out += "final ";
    if (f & kFuncSingular) out += "singular ";
    if (f & kFuncNative) out += "native ";
    if (f & kFuncLatent) out += "latent ";
    if (f & kFuncIterator) out += "iterator ";
    if (f & kFuncDelegate) out += "delegate ";
    if (f & kFuncEvent) out += "event ";
    return out.empty() ? "function " : out;
}

std::string property_decl(const Property& p) {
    std::string out = kind_text(p.kind);
    if (p.kind == PropKind::Array && p.inner) out += std::string("<") + kind_text(p.inner->kind) + ">";
    out += " " + name_text(p.name);
    if (p.array_dim > 1) out += "[" + std::to_string(p.array_dim) + "]";
    return out;
}

}  // namespace

std::string decompile(Runtime& rt, const Struct& s) {
    std::string out;
    const auto* fn = dynamic_cast<const Function*>(&s);
    if (fn) {
        out += flags_text(fn->function_flags);
        if (fn->return_value) out += std::string(kind_text(fn->return_value->kind)) + " ";
        out += name_text(fn->name) + "(";
        for (std::size_t i = 0; i < fn->params.size(); ++i) {
            const Property* p = fn->params[i];
            if (i) out += ", ";
            if (p->flags & kOptionalParm) out += "optional ";
            if (p->flags & kOutParm) out += "out ";
            out += property_decl(*p);
        }
        out += ")";
        if (fn->native_index) out += " [native " + std::to_string(fn->native_index) + "]";
        out += "\n";
        for (const auto& p : fn->own_properties)
            if (!(p->flags & (kParm | kReturnParm))) out += "    local " + property_decl(*p) + ";\n";
    } else {
        out += "state " + name_text(s.name);
        if (const auto* st = dynamic_cast<const State*>(&s); st && st->state_flags)
            out += " [flags " + std::to_string(st->state_flags) + "]";
        out += "\n";
    }
    if (!s.package) return out;
    Printer pr(rt, s);
    for (const Expr& e : s.code) {
        char at[16];
        std::snprintf(at, sizeof at, "  %04x: ", e.offset);
        std::string text = pr.expr(e);
        if (text.empty()) continue;
        out += at + text + "\n";
    }
    return out;
}

std::string decompile_class(Runtime& rt, const Class& c) {
    std::string out = "class " + name_text(c.name);
    if (c.super_class) out += " extends " + name_text(c.super_class->name);
    out += ";\n\n";
    for (const auto& p : c.own_properties) out += "var " + property_decl(*p) + ";\n";
    out += "\n";
    auto print_functions = [&](const State& st) {
        std::vector<const Function*> fns;
        for (const auto& [n, f] : st.functions) fns.push_back(f);
        std::sort(fns.begin(), fns.end(), [](const Function* a, const Function* b) { return name_text(a->name) < name_text(b->name); });
        for (const Function* f : fns) out += decompile(rt, *f) + "\n";
    };
    print_functions(c);
    std::vector<const State*> states;
    for (const auto& [n, st] : c.states) states.push_back(st);
    std::sort(states.begin(), states.end(), [](const State* a, const State* b) { return name_text(a->name) < name_text(b->name); });
    for (const State* st : states) {
        out += decompile(rt, *st);
        print_functions(*st);
        out += "end state " + name_text(st->name) + "\n\n";
    }
    return out;
}

}  // namespace lapifors::vm
