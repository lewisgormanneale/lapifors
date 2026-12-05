#include "unreal/script.h"

#include "platform/text.h"
#include "unreal/object_reader.h"

namespace lapifors::unreal {

namespace {

using detail::ParseError;
using detail::Reader;

constexpr std::uint32_t kMemObject = 4;  // in-memory size of an object reference
constexpr std::uint32_t kMemName = 4;    // ... and of a name
constexpr int kMaxDepth = 256;

class BytecodeParser {
public:
    BytecodeParser(Reader& r, const Package& pkg) : r_(r), pkg_(pkg) {}

    std::vector<Expr> statements(std::uint32_t script_size) {
        std::vector<Expr> out;
        while (mem_ < script_size) out.push_back(expr(0));
        if (mem_ != script_size)
            throw ParseError("bytecode ran " + std::to_string(mem_ - script_size) + " bytes past its size");
        return out;
    }

private:
    std::uint8_t u8() { mem_ += 1; return r_.u8(); }
    std::uint16_t u16() { mem_ += 2; return r_.u16(); }
    std::int32_t i32() { mem_ += 4; return r_.i32(); }
    float f32() { mem_ += 4; return r_.f32(); }
    ObjectRef object() { mem_ += kMemObject; return r_.object(); }
    std::int32_t name() {
        mem_ += kMemName;
        std::int32_t n = r_.index();
        if (n < 0 || static_cast<std::size_t>(n) >= pkg_.names().size()) throw ParseError("bad name in bytecode");
        return n;
    }

    // Arguments up to and including EndFunctionParms.
    void params(Expr& e, int depth) {
        for (int i = 0; i < 64; ++i) {
            Expr a = expr(depth + 1);
            if (a.token == static_cast<std::uint8_t>(Token::EndFunctionParms)) return;
            e.args.push_back(std::move(a));
        }
        throw ParseError("too many function arguments");
    }

    Expr expr(int depth) {
        if (depth > kMaxDepth) throw ParseError("bytecode nested too deeply");
        Expr e;
        e.offset = static_cast<std::uint16_t>(mem_);
        const std::uint64_t at = r_.tell();
        e.token = u8();
        const std::uint8_t t = e.token;
        auto sub = [&] { e.args.push_back(expr(depth + 1)); };
        if (t >= static_cast<std::uint8_t>(Token::FirstNative)) {
            e.native = t;
            params(e, depth);
            return e;
        }
        if (t >= static_cast<std::uint8_t>(Token::ExtendedNative)) {
            e.native = ((t - 0x60) << 8) | u8();
            params(e, depth);
            return e;
        }
        switch (t) {
            case 0x00: case 0x01: case 0x02:  // Local, Instance, Default variable
            case 0x20:                        // ObjectConst
            case 0x29:                        // NativeParm
                e.object = object();
                break;
            case 0x04: case 0x0D: case 0x2D: case 0x37:  // Return, GotoLabel, BoolVariable, DynArrayLength
                sub();
                break;
            case 0x05:  // Switch: property size, value
                e.i = u8();
                sub();
                break;
            case 0x06:  // Jump
                e.i = u16();
                break;
            case 0x07:  // JumpIfNot
                e.i = u16();
                sub();
                break;
            case 0x08: case 0x0B: case 0x16: case 0x17: case 0x25: case 0x26: case 0x27: case 0x28:
            case 0x2A: case 0x30: case 0x31: case 0x15:
                break;  // Stop, Nothing, EndFunctionParms, Self, IntZero/One, True/False, NoObject, IteratorPop/Next
            case 0x09:  // Assert: line, condition
                e.i = u16();
                sub();
                break;
            case 0x0A:  // Case: next case offset, then the value unless default
                e.i = u16();
                if (e.i != 0xFFFF) sub();
                break;
            case 0x0C:  // LabelTable
                for (int i = 0; i < 4096; ++i) {
                    std::int32_t n = name();
                    std::uint32_t off = static_cast<std::uint32_t>(i32());
                    e.labels.emplace_back(n, off);
                    if (iequals(pkg_.name(n), "None")) return e;
                }
                throw ParseError("label table too long");
            case 0x0E:  // EatString: evaluate a string and discard it
                sub();
                break;
            case 0x40: case 0x41:  // DynArrayInsert, DynArrayRemove: array, index, count
                sub();
                sub();
                sub();
                break;
            case 0x43:  // DelegateFunction: delegate property, function name, arguments
                e.object = object();
                e.name = name();
                params(e, depth);
                break;
            case 0x0F: case 0x10: case 0x14: case 0x1A: case 0x45:  // Let, DynArrayElement, LetBool, ArrayElement, LetDelegate
                sub();
                sub();
                break;
            case 0x11:  // New: outer, name, flags, class
                for (int i = 0; i < 4; ++i) sub();
                break;
            case 0x12: case 0x19:  // ClassContext, Context: object, skip, size, member
                sub();
                e.i = u16();
                e.i2 = u8();
                sub();
                break;
            case 0x13: case 0x2E:  // MetaCast, DynamicCast: class, value
                e.object = object();
                sub();
                break;
            case 0x18:  // Skip
                e.i = u16();
                sub();
                break;
            case 0x1B:  // VirtualFunction
                e.name = name();
                params(e, depth);
                break;
            case 0x1C:  // FinalFunction
                e.object = object();
                params(e, depth);
                break;
            case 0x38:  // GlobalFunction
                e.name = name();
                params(e, depth);
                break;
            case 0x1D:
                e.i = i32();
                break;
            case 0x1E:
                e.f[0] = f32();
                break;
            case 0x1F: {  // StringConst: zero-terminated Latin-1
                std::string s;
                for (int i = 0; i < 65536; ++i) {
                    char c = static_cast<char>(u8());
                    if (!c) break;
                    append_utf8(s, static_cast<unsigned char>(c));
                }
                e.str = std::move(s);
                break;
            }
            case 0x34: {  // UnicodeStringConst
                std::string s;
                for (int i = 0; i < 65536; ++i) {
                    std::uint16_t c = u16();
                    if (!c) break;
                    append_utf8(s, c);
                }
                e.str = std::move(s);
                break;
            }
            case 0x21:  // NameConst
            case 0x44:  // DelegateProperty: a function name used as a delegate value
                e.name = name();
                break;
            case 0x22:
                for (auto& v : e.r) v = i32();
                break;
            case 0x23:
                for (auto& v : e.f) v = f32();
                break;
            case 0x24: case 0x2C:
                e.i = u8();
                break;
            case 0x2F:  // Iterator: call, end offset
                sub();
                e.i = u16();
                break;
            case 0x32: case 0x33:  // StructCmpEq/Ne
                e.object = object();
                sub();
                sub();
                break;
            case 0x36:  // StructMember: member, struct value
                e.object = object();
                sub();
                break;
            case 0x39:  // PrimitiveCast
                e.i = u8();
                sub();
                break;
            default: {
                char buf[96];
                std::snprintf(buf, sizeof buf, "unknown bytecode token 0x%02X at memory offset %u (file +%llu)", t,
                              e.offset, static_cast<unsigned long long>(at));
                throw ParseError(buf);
            }
        }
        return e;
    }

    Reader& r_;
    const Package& pkg_;
    std::uint32_t mem_ = 0;
};

void read_struct(Reader& r, const Package& pkg, ScriptStruct& s) {
    s.super = r.object();
    s.next = r.object();
    s.script_text = r.object();
    s.children = r.object();
    s.friendly_name = r.index();
    s.cpp_text = r.object();
    s.line = r.i32();
    s.text_pos = r.i32();
    s.script_size = r.u32();
    if (s.script_size > 1u << 20) throw ParseError("script too large");
    BytecodeParser p(r, pkg);
    s.code = p.statements(s.script_size);
}

void read_state_part(Reader& r, ScriptState& s) {
    s.probe_mask = r.u32();
    s.probe_mask |= static_cast<std::uint64_t>(r.u32()) << 32;
    s.ignore_mask = r.u32();
    s.ignore_mask |= static_cast<std::uint64_t>(r.u32()) << 32;
    s.label_table_offset = r.u16();
    s.state_flags = r.u32();
}

template <typename T, typename F>
std::optional<T> read_with(const Package& pkg, ObjectRef ref, const char* cls, std::string& error, F&& body) {
    try {
        std::vector<std::uint8_t> bytes;
        std::string name;
        const std::size_t start = detail::open_object(pkg, ref, cls, bytes, name);
        Reader r(pkg, bytes, start);
        T out;
        body(r, out);
        if (r.tell() != r.size())
            throw ParseError(std::to_string(r.size() - r.tell()) + " bytes left over");
        return out;
    } catch (const ParseError& e) {
        error = e.what();
        return std::nullopt;
    }
}

}  // namespace

std::optional<ScriptFunction> read_script_function(const Package& pkg, ObjectRef ref, std::string& error) {
    return read_with<ScriptFunction>(pkg, ref, "Function", error, [&](Reader& r, ScriptFunction& f) {
        read_struct(r, pkg, f);
        f.native = r.u16();
        f.operator_precedence = r.u8();
        f.flags = r.u32();
        if (f.flags & kFuncNet) f.rep_offset = r.u16();
    });
}

std::optional<ScriptStruct> read_script_struct(const Package& pkg, ObjectRef ref, std::string& error) {
    return read_with<ScriptStruct>(pkg, ref, "Struct", error, [&](Reader& r, ScriptStruct& s) { read_struct(r, pkg, s); });
}

std::optional<ScriptState> read_script_state(const Package& pkg, ObjectRef ref, std::string& error) {
    return read_with<ScriptState>(pkg, ref, "State", error, [&](Reader& r, ScriptState& s) {
        read_struct(r, pkg, s);
        read_state_part(r, s);
    });
}

std::optional<ScriptClass> read_script_class(const Package& pkg, ObjectRef ref, std::string& error) {
    try {
        // A class's data has no tagged properties before its struct data.
        if (ref <= 0 || static_cast<std::size_t>(ref) > pkg.exports().size()) throw ParseError("not an export");
        const ExportEntry& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
        if (pkg.export_class(e) != "Class") throw ParseError("not a class");
        std::vector<std::uint8_t> bytes;
        if (!pkg.read_export_data(e, bytes)) throw ParseError("cannot read object data");
        auto start = skip_object_header(e, bytes);
        if (!start) throw ParseError("bad object header");
        Reader r(pkg, bytes, *start);
        ScriptClass c;
        read_struct(r, pkg, c);
        read_state_part(r, c);
        c.class_flags = r.u32();
        for (auto& b : c.guid) b = r.u8();
        const std::size_t deps = r.count(6);
        for (std::size_t i = 0; i < deps; ++i) {
            ClassDependency d;
            d.cls = r.object();
            d.deep = r.u32();
            d.script_text_crc = r.u32();
            c.dependencies.push_back(d);
        }
        const std::size_t imports = r.count(1);
        for (std::size_t i = 0; i < imports; ++i) c.package_imports.push_back(r.index());
        c.within = r.object();
        c.config_name = r.index();
        const std::size_t hidden = r.count(1);
        for (std::size_t i = 0; i < hidden; ++i) c.hide_categories.push_back(r.index());
        c.defaults_offset = static_cast<std::size_t>(r.tell());
        auto defaults = read_properties(pkg, bytes, c.defaults_offset, error);
        if (!defaults) throw ParseError("default properties: " + error);
        if (defaults->end() != bytes.size())
            throw ParseError(std::to_string(bytes.size() - defaults->end()) + " bytes left after the defaults");
        return c;
    } catch (const ParseError& e) {
        error = e.what();
        return std::nullopt;
    }
}

std::optional<ScriptProperty> read_script_property(const Package& pkg, ObjectRef ref, std::string& error) {
    if (ref <= 0 || static_cast<std::size_t>(ref) > pkg.exports().size()) {
        error = "not an export";
        return std::nullopt;
    }
    const std::string kind = pkg.export_class(pkg.exports()[static_cast<std::size_t>(ref - 1)]);
    return read_with<ScriptProperty>(pkg, ref, kind.c_str(), error, [&](Reader& r, ScriptProperty& p) {
        p.kind = kind;
        p.super = r.object();
        p.next = r.object();
        p.array_dim = r.i32();
        p.flags = r.u32();
        p.category = r.index();
        if (p.flags & kPropNet) p.rep_offset = r.u16();
        if (kind == "ByteProperty" || kind == "ObjectProperty" || kind == "StructProperty" ||
            kind == "ArrayProperty" || kind == "DelegateProperty") {
            p.inner = r.object();
        } else if (kind == "ClassProperty" || kind == "MapProperty") {
            p.inner = r.object();
            p.inner2 = r.object();
        } else if (kind == "FixedArrayProperty") {
            p.inner = r.object();
            p.count = r.i32();
        }
    });
}

std::optional<ScriptConst> read_script_const(const Package& pkg, ObjectRef ref, std::string& error) {
    return read_with<ScriptConst>(pkg, ref, "Const", error, [&](Reader& r, ScriptConst& c) {
        r.object();  // super field
        c.next = r.object();
        c.value = r.fstring();
    });
}

std::optional<ScriptEnum> read_script_enum(const Package& pkg, ObjectRef ref, std::string& error) {
    return read_with<ScriptEnum>(pkg, ref, "Enum", error, [&](Reader& r, ScriptEnum& e) {
        r.object();
        e.next = r.object();
        const std::size_t n = r.count(1);
        for (std::size_t i = 0; i < n; ++i) e.names.push_back(r.index());
    });
}

std::optional<std::string> read_text_buffer(const Package& pkg, ObjectRef ref, std::string& error) {
    return read_with<std::string>(pkg, ref, "TextBuffer", error, [&](Reader& r, std::string& text) {
        r.u32();  // pos
        r.u32();  // top
        text = r.fstring();
    });
}

}  // namespace lapifors::unreal
