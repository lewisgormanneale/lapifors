#include "vm/runtime.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <stdexcept>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/archive.h"
#include "unreal/properties.h"

namespace lapifors::vm {

using unreal::ObjectHandle;
using unreal::ObjectRef;
using unreal::Package;

namespace {

PropKind kind_of(const std::string& cls) {
    static const std::pair<const char*, PropKind> table[] = {
        {"ByteProperty", PropKind::Byte},     {"IntProperty", PropKind::Int},
        {"BoolProperty", PropKind::Bool},     {"FloatProperty", PropKind::Float},
        {"ObjectProperty", PropKind::Object}, {"ClassProperty", PropKind::Class},
        {"NameProperty", PropKind::Name},     {"StrProperty", PropKind::String},
        {"StructProperty", PropKind::Struct}, {"ArrayProperty", PropKind::Array},
        {"DelegateProperty", PropKind::Delegate}, {"MapProperty", PropKind::Map},
        {"FixedArrayProperty", PropKind::FixedArray}, {"PointerProperty", PropKind::Pointer},
    };
    for (const auto& [n, k] : table)
        if (cls == n) return k;
    throw std::runtime_error("unknown property class " + cls);
}

bool is_property_class(const std::string& cls) {
    return cls.size() > 8 && cls.compare(cls.size() - 8, 8, "Property") == 0;
}

// The outermost class export that contains `ref` (or `ref` itself if it is a class).
ObjectRef owning_class(const Package& pkg, ObjectRef ref) {
    ObjectRef cur = ref;
    for (int depth = 0; cur > 0 && depth < 16; ++depth) {
        const auto& e = pkg.exports()[static_cast<std::size_t>(cur - 1)];
        if (e.class_ref == 0) return cur;
        cur = e.outer;
    }
    return 0;
}

}  // namespace

Value Property::default_value() const {
    Value v;
    switch (kind) {
        case PropKind::Byte: v.type = ValueType::Byte; break;
        case PropKind::Int: v.type = ValueType::Int; break;
        case PropKind::Bool: v.type = ValueType::Bool; break;
        case PropKind::Float: v.type = ValueType::Float; break;
        case PropKind::Object: case PropKind::Class: v.type = ValueType::Object; break;
        case PropKind::Name: v.type = ValueType::Name; break;
        case PropKind::String: v.type = ValueType::String; break;
        case PropKind::Array: case PropKind::Map: v.type = ValueType::Array; break;
        case PropKind::Delegate: v.type = ValueType::Delegate; break;
        case PropKind::Struct:
            v.type = ValueType::Struct;
            if (struct_type) {
                v.elems.resize(static_cast<std::size_t>(struct_type->num_slots));
                for (const Property* p : struct_type->properties)
                    for (int i = 0; i < p->array_dim; ++i) v.elems[static_cast<std::size_t>(p->slot + i)] = p->default_value();
            }
            break;
        default: break;
    }
    return v;
}

Property* Struct::find_property(NameId n) const {
    for (Property* p : properties)
        if (p->name == n) return p;
    return nullptr;
}

Function* Class::find_function(NameId n) const {
    for (const Class* c = this; c; c = c->super_class)
        if (auto it = c->functions.find(n); it != c->functions.end()) return it->second;
    return nullptr;
}

State* Class::find_state(NameId n) const {
    for (const Class* c = this; c; c = c->super_class)
        if (auto it = c->states.find(n); it != c->states.end()) return it->second;
    return nullptr;
}

State* Class::auto_state() const {
    for (const Class* c = this; c; c = c->super_class)
        for (const auto& [n, st] : c->states)
            if (st->state_flags & kStateAuto) return st;
    return nullptr;
}

bool Class::is_a(const Class* other) const {
    for (const Class* c = this; c; c = c->super_class)
        if (c == other) return true;
    return false;
}

struct Runtime::Impl {
    Runtime& rt;
    std::map<ObjectHandle, std::unique_ptr<Struct>> fields;
    std::map<ObjectHandle, Property*> properties;  // property exports, by handle
    std::map<ObjectHandle, std::unique_ptr<Enum>> enums;
    std::map<ObjectHandle, Object*> objects;       // non-script objects referenced by scripts
    std::map<std::string, Class*> classes_by_name;  // lower-case "package.class" and "class"
    std::deque<Object> heap;
    std::map<int, Function*> natives_by_index;
    std::map<std::string, NativeFn> natives_by_name;  // "class.function", lower case
    std::map<std::string, IteratorFn> iterators_by_name;
    std::map<Function*, const NativeFn*> native_cache;
    std::map<std::string, NativeFn> overrides_by_name;  // script functions Lapifors replaces
    std::map<Function*, const NativeFn*> override_cache;
    std::map<std::string, Runtime::ScriptHooks> hooks_by_name;  // Lapifors additions around script functions
    std::map<Function*, const Runtime::ScriptHooks*> hooks_cache;
    std::size_t functions = 0, states = 0, structs = 0;
    std::set<Class*> linking;  // classes whose fields are being linked right now
    std::filesystem::path system_dir;
    struct PropKeyHash {
        std::size_t operator()(const std::pair<Class*, NameId>& k) const {
            return std::hash<const void*>()(k.first) * 31u ^ std::hash<NameId>()(k.second);
        }
    };
    std::unordered_map<std::pair<Class*, NameId>, Property*, PropKeyHash> prop_cache;
    // Which runtime this is, for per-thread caches that outlive one.
    const std::uint64_t serial = [] {
        static std::atomic<std::uint64_t> next{1};
        return next++;
    }();
    Value scratch;
    unreal::IniFile system_ini, user_ini;
    unreal::IniFile system_settings, user_settings;  // what the player changed
    std::map<std::string, std::optional<unreal::IniFile>> localization;  // lower-case package name

    explicit Impl(Runtime& r) : rt(r) {}

    // ---- Config and localization ----

    // Config properties take their value from [Package.Class] in the class's
    // config file; localized ones from [Class] in <Package>.int.
    void apply_config(Class& c) {
        const std::string pkg = name_text(c.package_name);
        const std::string cls = name_text(c.name);
        const std::string section = pkg + "." + cls;
        unreal::IniFile& ini = iequals(name_text(c.config_name), "User") ? user_ini : system_ini;
        const bool has_config = ini.has_section(section);
        for (Property* p : c.properties) {
            if ((p->flags & kConfig) && has_config) {
                if (p->kind == PropKind::Array && p->inner) {
                    auto values = ini.get_all(section, name_text(p->name));
                    if (values.empty()) continue;
                    Value arr = p->default_value();
                    arr.elems.clear();
                    for (const auto& text : values) {
                        Value e = p->inner->default_value();
                        rt.import_text(*p->inner, text, e);
                        arr.elems.push_back(std::move(e));
                    }
                    c.defaults->props[static_cast<std::size_t>(p->slot)] = std::move(arr);
                } else if (p->array_dim > 1) {
                    auto values = ini.get_all(section, name_text(p->name));
                    for (int i = 0; i < p->array_dim && i < static_cast<int>(values.size()); ++i)
                        if (!values[static_cast<std::size_t>(i)].empty())
                            rt.import_text(*p, values[static_cast<std::size_t>(i)], c.defaults->props[static_cast<std::size_t>(p->slot + i)]);
                } else if (auto v = ini.get(section, name_text(p->name))) {
                    rt.import_text(*p, *v, c.defaults->props[static_cast<std::size_t>(p->slot)]);
                }
            }
            if (p->flags & kLocalized) {
                const unreal::IniFile* loc = localization_file(pkg);
                if (!loc) continue;
                if (auto v = loc->get(cls, name_text(p->name)))
                    rt.import_text(*p, *v, c.defaults->props[static_cast<std::size_t>(p->slot)]);
            }
        }
    }

    const unreal::IniFile* localization_file(const std::string& package) {
        const std::string key = to_lower(package);
        auto it = localization.find(key);
        if (it == localization.end()) {
            std::optional<unreal::IniFile> f;
            // "Cutscenes\\0010Intro" names a file in a folder under System;
            // each part is matched without regard to case.
            std::filesystem::path dir = system_dir;
            std::string name = key;
            for (auto slash = name.find_first_of("\\/"); slash != std::string::npos; slash = name.find_first_of("\\/")) {
                const std::string part = name.substr(0, slash);
                name = name.substr(slash + 1);
                std::error_code ec;
                std::filesystem::path found;
                for (const auto& e : std::filesystem::directory_iterator(dir, ec))
                    if (to_lower(e.path().filename().string()) == part) found = e.path();
                if (found.empty()) {
                    dir.clear();
                    break;
                }
                dir = found;
            }
            std::error_code ec;
            if (!dir.empty())
                for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
                    const std::string file = to_lower(e.path().filename().string());
                    if (file == name + "." + to_lower(rt.language)) {
                        f = unreal::IniFile::load(e.path());
                        break;
                    }
                }
            it = localization.emplace(key, std::move(f)).first;
        }
        return it->second ? &*it->second : nullptr;
    }

    // ---- Linking ----

    Struct* field(const Package& pkg, ObjectRef ref) {
        ObjectHandle h = rt.packages_.resolve(pkg, ref);
        if (!h) return nullptr;
        if (auto it = fields.find(h); it != fields.end()) return it->second.get();
        const ObjectRef cls_ref = owning_class(*h.pkg, h.ref);
        if (!cls_ref) return nullptr;
        link_class(*h.pkg, cls_ref);
        auto it = fields.find(h);
        return it == fields.end() ? nullptr : it->second.get();
    }

    Property* property(const Package& pkg, ObjectRef ref) {
        ObjectHandle h = rt.packages_.resolve(pkg, ref);
        if (!h) return nullptr;
        if (auto it = properties.find(h); it != properties.end()) return it->second;
        const ObjectRef cls_ref = owning_class(*h.pkg, h.ref);
        if (cls_ref) link_class(*h.pkg, cls_ref);
        auto it = properties.find(h);
        return it == properties.end() ? nullptr : it->second;
    }

    Enum* enum_type(const Package& pkg, ObjectRef ref) {
        ObjectHandle h = rt.packages_.resolve(pkg, ref);
        if (!h) return nullptr;
        if (auto it = enums.find(h); it != enums.end()) return it->second.get();
        std::string error;
        auto e = unreal::read_script_enum(*h.pkg, h.ref, error);
        auto out = std::make_unique<Enum>();
        out->name = intern(h.pkg->object_name(h.ref));
        if (e)
            for (auto n : e->names) out->values.push_back(intern(h.pkg->name(n)));
        return (enums[h] = std::move(out)).get();
    }

    Class* as_class(Struct* s) { return dynamic_cast<Class*>(s); }

    std::unique_ptr<Property> make_property(const Package& pkg, ObjectRef ref) {
        std::string error;
        auto sp = unreal::read_script_property(pkg, ref, error);
        if (!sp) throw std::runtime_error(pkg.object_path(ref) + ": " + error);
        auto p = std::make_unique<Property>();
        p->name = intern(pkg.object_name(ref));
        p->kind = kind_of(sp->kind);
        p->flags = sp->flags;
        p->array_dim = std::max(1, sp->array_dim);
        switch (p->kind) {
            case PropKind::Byte:
                if (sp->inner) p->enum_type = enum_type(pkg, sp->inner);
                break;
            case PropKind::Object: case PropKind::Class:
                // Resolved when needed: linking another class here could see this one half-built.
                break;
            case PropKind::Struct:
                p->struct_type = dynamic_cast<ScriptStructType*>(field(pkg, sp->inner));
                // A struct of a class that is still linking (a function of
                // Object with a local Rotator, linked before the Rotator struct
                // itself) is linked here, ahead of its turn.
                if (!p->struct_type)
                    if (ObjectHandle h = rt.packages_.resolve(pkg, sp->inner);
                        h && h.ref > 0 && h.pkg->export_class(h.pkg->exports()[static_cast<std::size_t>(h.ref - 1)]) == "Struct") {
                        std::string serr;
                        if (auto st = unreal::read_script_struct(*h.pkg, h.ref, serr)) {
                            link_struct(*h.pkg, h.ref, *st);
                            if (auto it = fields.find(h); it != fields.end())
                                p->struct_type = dynamic_cast<ScriptStructType*>(it->second.get());
                        }
                    }
                break;
            case PropKind::Array:
                if (sp->inner) p->inner = make_property(pkg, sp->inner);
                break;
            case PropKind::Delegate:
                break;
            default: break;
        }
        return p;
    }

    // Lays out the properties among `first`'s field chain and links nested fields.
    void link_children(const Package& pkg, ObjectRef first, Struct& owner, Class* cls, State* state) {
        for (ObjectRef child = first; child > 0;) {
            const auto& e = pkg.exports()[static_cast<std::size_t>(child - 1)];
            const std::string kind = pkg.export_class(e);
            ObjectRef next = 0;
            std::string error;
            if (is_property_class(kind)) {
                auto sp = unreal::read_script_property(pkg, child, error);
                if (!sp) throw std::runtime_error(pkg.object_path(child) + ": " + error);
                next = sp->next;
                auto p = make_property(pkg, child);
                p->slot = owner.num_slots;
                owner.num_slots += p->array_dim;
                owner.properties.push_back(p.get());
                properties[{&pkg, child}] = p.get();
                owner.own_properties.push_back(std::move(p));
            } else if (kind == "Function") {
                auto sf = unreal::read_script_function(pkg, child, error);
                if (!sf) throw std::runtime_error(pkg.object_path(child) + ": " + error);
                next = sf->next;
                link_function(pkg, child, *sf, cls, state);
            } else if (kind == "State") {
                auto ss = unreal::read_script_state(pkg, child, error);
                if (!ss) throw std::runtime_error(pkg.object_path(child) + ": " + error);
                next = ss->next;
                link_state(pkg, child, *ss, cls);
            } else if (kind == "Struct") {
                auto st = unreal::read_script_struct(pkg, child, error);
                if (!st) throw std::runtime_error(pkg.object_path(child) + ": " + error);
                next = st->next;
                link_struct(pkg, child, *st);
            } else if (kind == "Const") {
                auto c = unreal::read_script_const(pkg, child, error);
                next = c ? c->next : 0;
            } else if (kind == "Enum") {
                auto en = unreal::read_script_enum(pkg, child, error);
                next = en ? en->next : 0;
                enum_type(pkg, child);
            } else {
                break;
            }
            child = next;
        }
    }

    void set_code(Struct& s, const Package& pkg, std::vector<unreal::Expr> code) {
        s.package = &pkg;
        s.code = std::move(code);
        for (std::size_t i = 0; i < s.code.size(); ++i) s.statement_at[s.code[i].offset] = i;
    }

    void link_struct(const Package& pkg, ObjectRef ref, const unreal::ScriptStruct& data) {
        ObjectHandle h{&pkg, ref};
        if (fields.count(h)) return;
        auto st = std::make_unique<ScriptStructType>();
        ScriptStructType* s = st.get();
        fields[h] = std::move(st);
        ++structs;
        s->name = intern(pkg.object_name(ref));
        s->path = pkg.name_of_package() + "." + pkg.object_path(ref);
        if (data.super) {
            s->super = field(pkg, data.super);
            if (s->super) {
                s->properties = s->super->properties;
                s->num_slots = s->super->num_slots;
            }
        }
        link_children(pkg, data.children, *s, nullptr, nullptr);
    }

    void link_function(const Package& pkg, ObjectRef ref, const unreal::ScriptFunction& data, Class* cls, State* state) {
        ObjectHandle h{&pkg, ref};
        if (fields.count(h)) return;
        auto fn = std::make_unique<Function>();
        Function* f = fn.get();
        fields[h] = std::move(fn);
        ++functions;
        f->name = intern(pkg.object_name(ref));
        f->path = pkg.name_of_package() + "." + pkg.object_path(ref);
        f->function_flags = data.flags;
        f->native_index = data.native;
        f->operator_precedence = data.operator_precedence;
        if (data.friendly_name >= 0) f->friendly_name = pkg.name(data.friendly_name);
        f->owner = cls;
        f->state = state;
        link_children(pkg, data.children, *f, cls, state);
        for (Property* p : f->properties) {
            if (p->flags & kReturnParm)
                f->return_value = p;
            else if (p->flags & kParm)
                f->params.push_back(p);
        }
        set_code(*f, pkg, data.code);
        if (f->native_index > 0) natives_by_index[f->native_index] = f;
        if (state)
            state->functions[f->name] = f;
        else if (cls)
            cls->functions[f->name] = f;
    }

    std::vector<std::pair<State*, ObjectHandle>> pending_state_supers;
    void link_state(const Package& pkg, ObjectRef ref, const unreal::ScriptState& data, Class* cls) {
        ObjectHandle h{&pkg, ref};
        if (fields.count(h)) return;
        auto st = std::make_unique<State>();
        State* s = st.get();
        fields[h] = std::move(st);
        ++states;
        s->name = intern(pkg.object_name(ref));
        s->path = pkg.name_of_package() + "." + pkg.object_path(ref);
        s->owner = cls;
        s->ignore_mask = data.ignore_mask;
        s->state_flags = data.state_flags;
        s->label_table_offset = data.label_table_offset;
        if (data.super) {
            s->super = field(pkg, data.super);
            // A state that extends another state of the same class, linked
            // later (StateFirstPuzzle extends StatePuzzle): found when the
            // class is done.
            if (!s->super) pending_state_supers.push_back({s, ObjectHandle{&pkg, data.super}});
        }
        link_children(pkg, data.children, *s, cls, s);
        set_code(*s, pkg, data.code);
        cls->states[s->name] = s;
    }

    Class* link_class(const Package& pkg, ObjectRef ref) {
        ObjectHandle h{&pkg, ref};
        if (auto it = fields.find(h); it != fields.end()) return as_class(it->second.get());
        std::string error;
        auto data = unreal::read_script_class(pkg, ref, error);
        if (!data) throw std::runtime_error(pkg.name_of_package() + "." + pkg.object_path(ref) + ": " + error);
        auto owned = std::make_unique<Class>();
        Class* c = owned.get();
        fields[h] = std::move(owned);
        c->name = intern(pkg.object_name(ref));
        c->path = pkg.name_of_package() + "." + pkg.object_path(ref);
        c->package_name = intern(pkg.name_of_package());
        c->owner = c;
        c->class_flags = data->class_flags;
        c->config_name = intern(pkg.name(data->config_name));
        classes_by_name[to_lower(pkg.name_of_package() + "." + pkg.object_name(ref))] = c;
        classes_by_name.emplace(to_lower(pkg.object_name(ref)), c);
        if (data->super) {
            c->super_class = as_class(field(pkg, data->super));
            c->super = c->super_class;
            if (c->super_class && linking.count(c->super_class) && rt.log)
                rt.log("warning: " + c->path + " linked before its super class was complete");
            if (c->super_class) {
                c->properties = c->super_class->properties;
                c->num_slots = c->super_class->num_slots;
            }
        }
        linking.insert(c);
        link_children(pkg, data->children, *c, c, nullptr);
        linking.erase(c);
        for (auto it = pending_state_supers.begin(); it != pending_state_supers.end();) {
            if (it->first->owner != c) {
                ++it;
                continue;
            }
            it->first->super = field(*it->second.pkg, it->second.ref);
            it = pending_state_supers.erase(it);
        }
        set_code(*c, pkg, data->code);
        if (data->within) c->within = as_class(field(pkg, data->within));
        // Defaults: the super class's, then this class's own.
        c->defaults = new_object(c, nullptr, intern("Default__" + pkg.object_name(ref)), /*apply_defaults=*/false);
        if (c->super_class && c->super_class->defaults)
            for (std::size_t i = 0; i < c->super_class->defaults->props.size(); ++i)
                c->defaults->props[i] = c->super_class->defaults->props[i];
        std::vector<std::uint8_t> bytes;
        pkg.read_export_data(pkg.exports()[static_cast<std::size_t>(ref - 1)], bytes);
        apply_tagged(pkg, bytes, data->defaults_offset, *c, c->defaults->props);
        apply_config(*c);
        return c;
    }

    // ---- Defaults (tagged properties) ----

    Value decode(const Package& pkg, std::span<const std::uint8_t> bytes, std::size_t offset, std::size_t size,
                 const Property& p, bool in_array = false) {
        MemoryByteSource src(bytes);
        unreal::Archive ar(src);
        ar.seek(offset);
        Value v = p.default_value();
        switch (p.kind) {
            case PropKind::Byte: v.i = ar.u8(); break;
            case PropKind::Int: v.i = ar.i32(); break;
            case PropKind::Float: {
                std::uint32_t b = ar.u32();
                std::memcpy(&v.f, &b, 4);
                break;
            }
            case PropKind::Bool: v.i = in_array ? ar.u8() : 0; break;
            case PropKind::Name: v.i = intern(pkg.name(ar.compact_index())); break;
            case PropKind::String: v.s = ar.fstring(); break;
            case PropKind::Object: case PropKind::Class: v.o = object_for(pkg, ar.compact_index()); break;
            case PropKind::Delegate: {
                v.o = object_for(pkg, ar.compact_index());
                v.i = intern(pkg.name(ar.compact_index()));
                break;
            }
            case PropKind::Struct:
                if (p.struct_type) decode_struct(pkg, bytes, offset, size, *p.struct_type, v);
                break;
            case PropKind::Array: {
                const std::int32_t n = ar.compact_index();
                std::size_t pos = static_cast<std::size_t>(ar.tell());
                if (!p.inner || n < 0 || n > 1 << 20) break;
                for (std::int32_t i = 0; i < n && pos < offset + size; ++i) {
                    std::size_t len = element_size(pkg, bytes, pos, offset + size, *p.inner);
                    v.elems.push_back(decode(pkg, bytes, pos, len, *p.inner, true));
                    pos += len;
                }
                break;
            }
            default: break;
        }
        return v;
    }

    // Serialized size of one array element starting at `pos`.
    std::size_t element_size(const Package& pkg, std::span<const std::uint8_t> bytes, std::size_t pos, std::size_t end,
                             const Property& p) {
        MemoryByteSource src(bytes);
        unreal::Archive ar(src);
        ar.seek(pos);
        switch (p.kind) {
            case PropKind::Byte: case PropKind::Bool: return 1;
            case PropKind::Int: case PropKind::Float: return 4;
            case PropKind::Name: case PropKind::Object: case PropKind::Class: ar.compact_index(); break;
            case PropKind::String: ar.fstring(); break;
            case PropKind::Struct:
                if (p.struct_type && native_struct_size(*p.struct_type)) return native_struct_size(*p.struct_type);
                {
                    std::string error;
                    auto props = unreal::read_properties(pkg, bytes.subspan(0, end), pos, error);
                    return props ? props->end() - pos : end - pos;
                }
            default: return end - pos;
        }
        return static_cast<std::size_t>(ar.tell()) - pos;
    }

    static std::size_t native_struct_size(const Struct& s) {
        const std::string& n = name_text(s.name);
        if (iequals(n, "Vector") || iequals(n, "Rotator")) return 12;
        if (iequals(n, "Color")) return 4;
        return 0;
    }

    void decode_struct(const Package& pkg, std::span<const std::uint8_t> bytes, std::size_t offset, std::size_t size,
                       const ScriptStructType& st, Value& v) {
        if (std::size_t n = native_struct_size(st); n && size == n) {
            // Members in declaration order: X, Y, Z / Pitch, Yaw, Roll / B, G, R, A.
            MemoryByteSource src(bytes);
            unreal::Archive ar(src);
            ar.seek(offset);
            for (const Property* m : st.properties) {
                Value& slot = v.elems[static_cast<std::size_t>(m->slot)];
                if (m->kind == PropKind::Float) {
                    std::uint32_t b = ar.u32();
                    std::memcpy(&slot.f, &b, 4);
                } else if (m->kind == PropKind::Int) {
                    slot.i = ar.i32();
                } else if (m->kind == PropKind::Byte) {
                    slot.i = ar.u8();
                }
            }
            return;
        }
        apply_tagged(pkg, bytes.subspan(0, offset + size), offset, st, v.elems);
    }

    void apply_tagged(const Package& pkg, std::span<const std::uint8_t> bytes, std::size_t offset, const Struct& owner,
                      std::vector<Value>& slots) {
        std::string error;
        auto props = unreal::read_properties(pkg, bytes, offset, error);
        if (!props) {
            if (rt.log) rt.log("defaults of " + owner.path + ": " + error);
            return;
        }
        for (const auto& tp : props->all()) {
            Property* p = owner.find_property(intern(tp.name));
            if (!p || tp.array_index >= p->array_dim) continue;
            Value& slot = slots[static_cast<std::size_t>(p->slot + tp.array_index)];
            if (!tag_fits(tp.type, p->kind)) {
                // Unreal skips a value whose tag type differs from the class's
                // property ("Type mismatch"), leaving the inherited default.
                if (rt.log) rt.log("default " + tp.name + " of " + owner.path + ": type mismatch, skipped");
                continue;
            }
            if (p->kind == PropKind::Bool) {
                slot = Value::boolean(tp.bool_value);
                continue;
            }
            try {
                slot = decode(pkg, bytes, tp.value_offset, tp.size, *p);
            } catch (const std::exception& e) {
                if (rt.log) rt.log("default " + tp.name + " of " + owner.path + ": " + e.what());
            }
        }
    }

    // ---- Objects ----

    void apply_object_properties(const Package& pkg, ObjectRef ref, const Class& c, Object& o) {
        const auto& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
        std::vector<std::uint8_t> bytes;
        if (!pkg.read_export_data(e, bytes)) return;
        auto start = unreal::skip_object_header(e, bytes);
        if (!start) return;
        apply_tagged(pkg, bytes, *start, c, o.props);
    }

    // Whether a tagged value's type can fill a property of this kind.
    static bool tag_fits(unreal::PropertyType t, PropKind k) {
        using T = unreal::PropertyType;
        switch (k) {
            case PropKind::Byte: return t == T::Byte;
            case PropKind::Int: return t == T::Int;
            case PropKind::Bool: return t == T::Bool;
            case PropKind::Float: return t == T::Float;
            case PropKind::Object: case PropKind::Class: return t == T::Object || t == T::Class;
            case PropKind::Name: return t == T::Name;
            case PropKind::String: return t == T::Str;
            case PropKind::Struct: return t == T::Struct || t == T::Vector || t == T::Rotator;
            case PropKind::Array: return t == T::Array;
            case PropKind::Delegate: return t == T::Delegate;
            default: return true;
        }
    }

    std::map<std::string, std::size_t> missing_natives;

    Object* new_object(Class* cls, Object* outer, NameId name, bool apply_defaults = true) {
        heap.emplace_back();
        Object* o = &heap.back();
        o->serial = heap.size() - 1;  // objects are never freed: the heap only grows
        o->cls = cls;
        o->outer = outer;
        o->name = name;
        if (cls) {
            if (apply_defaults && cls->defaults) {
                o->props = cls->defaults->props;
            } else {
                o->props.resize(static_cast<std::size_t>(cls->num_slots));
                for (const Property* p : cls->properties)
                    for (int i = 0; i < p->array_dim; ++i) o->props[static_cast<std::size_t>(p->slot + i)] = p->default_value();
            }
            set_intrinsic_properties(o);
        }
        return o;
    }

    // Core.Object's own variables (Class, Name, Outer) mirror the object.
    void set_intrinsic_properties(Object* o) {
        static const NameId kClass = intern("Class"), kName = intern("Name"), kOuter = intern("Outer");
        auto set = [&](NameId n, Value v) {
            if (Property* p = o->cls->find_property(n); p && static_cast<std::size_t>(p->slot) < o->props.size())
                o->props[static_cast<std::size_t>(p->slot)] = std::move(v);
        };
        if (o->cls->class_object) set(kClass, Value::object(o->cls->class_object));
        set(kName, Value::name(o->name));
        set(kOuter, Value::object(o->outer));
    }

    // Objects a class's default properties define inline (a menu page's
    // buttons, say) belong to each object made from the class: the new object
    // gets its own copies, its references point at them, and their delegates
    // that name the class's functions are bound to the new object.
    Class* actor_class = nullptr;
    bool looked_for_actor = false;
    void instance_subobjects(Object* o, bool copy_templates, int depth = 0) {
        ObjectMap<Object*> copies;
        auto is_template = [&](const Object* t) {
            return copy_templates && t && t != o && t->outer && t->outer->as_class && o->cls->is_a(t->outer->as_class);
        };
        std::function<Object*(Object*)> copy;
        std::function<void(Value&)> fix = [&](Value& v) {
            if (v.type == ValueType::Object && is_template(v.o)) v.o = copy(v.o);
            if (v.type == ValueType::Delegate && v.i && (!v.o || (v.o->as_class && o->cls->is_a(v.o->as_class)))) {
                // A default delegate names a function of the class (stored
                // as bound to the class): bind it to the new object.
                if (o->cls->find_function(static_cast<NameId>(v.i))) v.o = o;
            }
            for (Value& e : v.elems) fix(e);
        };
        copy = [&](Object* t) -> Object* {
            if (auto it = copies.find(t); it != copies.end()) return it->second;
            Object* c = new_object(t->cls, o, t->name, false);
            c->props = t->props;
            set_intrinsic_properties(c);
            copies[t] = c;
            for (Value& v : c->props) fix(v);
            // The copy's own class may define subobjects too (a combo box's list).
            if (depth < 8) instance_subobjects(c, true, depth + 1);
            return c;
        };
        for (Value& v : o->props) fix(v);
    }

    // An object referenced from script: a class, or an asset loaded lazily.
    // Classes that exist only inside the engine (Core.Class, Core.Function, ...).
    std::map<NameId, std::unique_ptr<Class>> intrinsics;
    Object* intrinsic_class(NameId name) {
        auto& c = intrinsics[name];
        if (!c) {
            c = std::make_unique<Class>();
            c->name = name;
            // Engine-only subclasses of script classes keep their parent's properties.
            static const std::map<std::string, std::pair<const char*, const char*>> parents = {
                {"viewport", {"Engine", "Player"}},  {"client", {"Engine", "Object"}},
                {"primitive", {"Engine", "Object"}}, {"mesh", {"Engine", "Primitive"}},
                {"lodmesh", {"Engine", "Mesh"}},     {"skeletalmesh", {"Engine", "LodMesh"}},
                {"vertmesh", {"Engine", "LodMesh"}}, {"staticmesh", {"Engine", "Primitive"}},
                {"meshanimation", {"Engine", "Object"}}};
            Class* super = nullptr;
            std::string package = "Core";
            if (auto it = parents.find(to_lower(name_text(name))); it != parents.end()) {
                package = it->second.first;
                super = rt.find_class(package, it->second.second);
                // The parent may itself exist only inside the engine.
                if (!super && !iequals(it->second.second, "Object")) super = intrinsic_class(intern(it->second.second))->as_class;
            }
            if (!super) super = find_loaded("core.object");
            c->path = package + "." + name_text(name);
            c->package_name = intern(package);
            c->super_class = super;
            c->super = super;
            if (super) {
                c->properties = super->properties;
                c->num_slots = super->num_slots;
            }
            c->class_object = new_object(nullptr, nullptr, name, false);
            c->class_object->as_class = c.get();
            classes_by_name.emplace(to_lower(name_text(name)), c.get());
            classes_by_name.emplace(to_lower(c->path), c.get());
        }
        return c->class_object;
    }
    Class* find_loaded(const std::string& key) {
        auto it = classes_by_name.find(key);
        return it == classes_by_name.end() ? nullptr : it->second;
    }

    Object* object_for(const Package& pkg, ObjectRef ref) {
        if (!ref) return nullptr;
        ObjectHandle h = rt.packages_.resolve(pkg, ref);
        if (!h) {
            if (ref < 0 && iequals(unreal::PackageSet::class_of(pkg, ref), "Class"))
                return intrinsic_class(intern(pkg.object_name(ref)));
            return nullptr;
        }
        if (auto it = objects.find(h); it != objects.end()) return it->second;
        const auto& e = h.pkg->exports()[static_cast<std::size_t>(h.ref - 1)];
        Object* o = nullptr;
        if (e.class_ref == 0) {
            Class* c = link_class(*h.pkg, h.ref);
            o = new_object(nullptr, nullptr, c->name, false);
            o->as_class = c;
            c->class_object = o;
        } else {
            Class* c = as_class(field(*h.pkg, e.class_ref));
            // Engine-only classes (Font, Texture's kin in some packages) have no export.
            if (!c && e.class_ref < 0) c = intrinsic_class(intern(h.pkg->object_name(e.class_ref)))->as_class;
            o = new_object(c, nullptr, intern(h.pkg->object_name(h.ref)), true);
            o->source = h;
            objects[h] = o;  // before its properties, which may refer back to it
            if (c) apply_object_properties(*h.pkg, h.ref, *c, *o);
            if (e.outer) o->outer = object_for(*h.pkg, e.outer);
            if (c) set_intrinsic_properties(o);
            return o;
        }
        objects[h] = o;
        return o;
    }
};

Runtime::Runtime(std::filesystem::path system)
    : impl_(std::make_unique<Impl>(*this)), packages_(system.parent_path()) {
    impl_->system_dir = system;
    save_dir = system.parent_path() / "Save";
    // The game's own settings, then the player's: the original game copies these
    // to its own ini files on first run.
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(system, ec)) {
        const std::string file = to_lower(e.path().filename().string());
        if (file == "default.ini") {
            if (auto ini = unreal::IniFile::load(e.path())) impl_->system_ini = std::move(*ini);
        } else if (file == "defuser.ini") {
            if (auto ini = unreal::IniFile::load(e.path())) impl_->user_ini = std::move(*ini);
        }
    }
    // Then what the player changed on earlier runs.
    for (const char* which : {"System", "User"}) {
        const bool user = std::string_view(which) == "User";
        if (auto ini = unreal::IniFile::load(system.parent_path() / (std::string("Lapifors") + which + ".ini"))) {
            (user ? impl_->user_ini : impl_->system_ini).apply(*ini);
            (user ? impl_->user_settings : impl_->system_settings) = std::move(*ini);
        }
    }
}

std::optional<std::string> Runtime::player_setting(std::string_view which, std::string_view section,
                                                    std::string_view key) const {
    return (iequals(which, "User") ? impl_->user_settings : impl_->system_settings).get(section, key);
}

void Runtime::set_setting(std::string_view which, std::string_view section, std::string_view key, std::string value) {
    const bool user = iequals(which, "User");
    (user ? impl_->user_ini : impl_->system_ini).set(section, key, value);
    unreal::IniFile& settings = user ? impl_->user_settings : impl_->system_settings;
    settings.set(section, key, std::move(value));
    // Never written into the source tree (game data placed there for testing).
    const std::filesystem::path file = impl_->system_dir.parent_path() / (std::string("Lapifors") + (user ? "User" : "System") + ".ini");
    if (is_inside_lapifors_repo(file)) return;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (out) out << "; Settings changed in Lapifors (the options menu); read over the game's own ini files.\n" << settings.text();
    else if (log) log("cannot save settings to " + path_to_utf8(file));
}

const std::filesystem::path& Runtime::system_dir() const { return impl_->system_dir; }

unreal::IniFile& Runtime::config(std::string_view which) {
    return iequals(which, "User") ? impl_->user_ini : impl_->system_ini;
}

std::string Runtime::localize(std::string_view section, std::string_view key, std::string_view package) {
    if (const unreal::IniFile* f = impl_->localization_file(std::string(package)))
        if (auto v = f->get(section, key)) {
            std::string text = *v;
            if (localize_filter) localize_filter(text);
            return text;
        }
    return "<?" + language + "?" + std::string(package) + "." + std::string(section) + "." + std::string(key) + "?>";
}

namespace {

// Splits "(A=1,B=(X=2,Y=3),C="x,y")" into its top-level "Key=Value" parts.
std::vector<std::pair<std::string, std::string>> struct_fields(std::string_view text) {
    std::vector<std::pair<std::string, std::string>> out;
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    if (text.size() < 2 || text.front() != '(') return out;
    text = text.substr(1, text.rfind(')') == std::string_view::npos ? text.size() - 1 : text.rfind(')') - 1);
    int depth = 0;
    bool quoted = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        const char c = i < text.size() ? text[i] : ',';
        if (c == '"') quoted = !quoted;
        if (quoted) continue;
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (c == ',' && depth == 0) {
            std::string_view part = text.substr(start, i - start);
            const auto eq = part.find('=');
            if (eq != std::string_view::npos) out.emplace_back(std::string(part.substr(0, eq)), std::string(part.substr(eq + 1)));
            start = i + 1;
        }
    }
    return out;
}

}  // namespace

bool Runtime::import_text(const Property& p, std::string_view text, Value& out) {
    std::string t(text);
    if (t.size() >= 2 && t.front() == '"' && t.back() == '"') t = t.substr(1, t.size() - 2);
    switch (p.kind) {
        case PropKind::Int: out = Value::integer(std::atoi(t.c_str())); return true;
        case PropKind::Float: out = Value::flt(static_cast<float>(std::atof(t.c_str()))); return true;
        case PropKind::Bool: out = Value::boolean(iequals(t, "true") || t == "1" || iequals(t, "yes")); return true;
        case PropKind::Byte:
            if (p.enum_type) {
                for (std::size_t i = 0; i < p.enum_type->values.size(); ++i)
                    if (iequals(name_text(p.enum_type->values[i]), t)) {
                        out = Value::byte(static_cast<std::uint8_t>(i));
                        return true;
                    }
            }
            out = Value::byte(static_cast<std::uint8_t>(std::atoi(t.c_str())));
            return true;
        case PropKind::Name: {
            // A name is one token: text after a space is not part of it (the
            // cutscene reader sets an anim name from "ScabbersFall rate=.2").
            if (const auto end = t.find_first_of(" \t,)"); end != std::string::npos) t.resize(end);
            out = Value::name(t.empty() || iequals(t, "None") ? 0 : intern(t));
            return true;
        }
        case PropKind::String: out = Value::string(t); return true;
        case PropKind::Class: case PropKind::Object: {
            if (t.empty() || iequals(t, "None")) {
                out = Value::object(nullptr);
                return true;
            }
            // Class'Pkg.Name' or Pkg.Name
            if (auto q = t.find('\''); q != std::string::npos && t.back() == '\'') t = t.substr(q + 1, t.size() - q - 2);
            Object* o = nullptr;
            if (p.kind == PropKind::Class) {
                o = load_object(t, intrinsic_class("Class"));
            } else {
                o = load_object(t, nullptr);
            }
            out = Value::object(o);
            return o != nullptr;
        }
        case PropKind::Struct: {
            if (!p.struct_type) return false;
            if (out.type != ValueType::Struct) out = p.default_value();
            for (const auto& [key, value] : struct_fields(t)) {
                Property* member = p.struct_type->find_property(intern(key));
                if (!member || static_cast<std::size_t>(member->slot) >= out.elems.size()) continue;
                import_text(*member, value, out.elems[static_cast<std::size_t>(member->slot)]);
            }
            return true;
        }
        default: return false;
    }
}

Runtime::~Runtime() = default;

Class* Runtime::find_class(std::string_view package, std::string_view name) {
    std::string key = to_lower(std::string(package) + "." + std::string(name));
    if (auto it = impl_->classes_by_name.find(key); it != impl_->classes_by_name.end()) return it->second;
    const unreal::Package* pkg = packages_.get(std::string(package));
    if (!pkg) return nullptr;
    unreal::ObjectRef ref = pkg->find_export(name, "Class");
    if (!ref) return nullptr;
    return impl_->link_class(*pkg, ref);
}

Class* Runtime::find_class(std::string_view qualified) {
    const auto dot = qualified.find('.');
    if (dot != std::string_view::npos) return find_class(qualified.substr(0, dot), qualified.substr(dot + 1));
    auto it = impl_->classes_by_name.find(to_lower(qualified));
    return it == impl_->classes_by_name.end() ? nullptr : it->second;
}

Value& Runtime::prop(Object* o, std::string_view name) {
    if (!o || !o->cls) return impl_->scratch = Value();
    // The engine's C++ asks for a few properties by literal name, many times
    // a tick: a small per-thread cache keyed by the class and where the text
    // lives skips interning and the table (the text is compared too, so a
    // reused buffer holding other text misses).
    struct Entry { std::uint64_t serial = 0; const Class* cls = nullptr; const char* data = nullptr; std::string copy; Property* p = nullptr; };
    thread_local Entry cache[16384];
    Entry& e = cache[((reinterpret_cast<std::uintptr_t>(o->cls) >> 4) * 31u ^ (reinterpret_cast<std::uintptr_t>(name.data()) >> 2) ^ name.size()) & 16383];
    Property* p;
    if (e.serial == impl_->serial && e.cls == o->cls && e.data == name.data() && std::string_view(e.copy) == name) {
        p = e.p;
    } else {
        const auto key = std::make_pair(o->cls, intern(name));
        auto it = impl_->prop_cache.find(key);
        if (it == impl_->prop_cache.end()) it = impl_->prop_cache.emplace(key, o->cls->find_property(key.second)).first;
        p = it->second;
        e.serial = impl_->serial;
        e.cls = o->cls;
        e.data = name.data();
        e.copy.assign(name);
        e.p = p;
    }
    if (!p || static_cast<std::size_t>(p->slot) >= o->props.size()) return impl_->scratch = Value();
    return o->props[static_cast<std::size_t>(p->slot)];
}

const Enum* Runtime::enum_for(const Object* o) const {
    if (!o || !o->source) return nullptr;
    auto it = impl_->enums.find(o->source);
    return it == impl_->enums.end() ? nullptr : it->second.get();
}

Class* Runtime::intrinsic_class(std::string_view name) { return impl_->intrinsic_class(intern(name))->as_class; }

Object* Runtime::new_object(Class* cls, Object* outer, NameId name) {
    Object* o = impl_->new_object(cls, outer, name);
    if (!impl_->looked_for_actor) {
        impl_->looked_for_actor = true;
        impl_->actor_class = find_class("Engine", "Actor");
    }
    if (cls) impl_->instance_subobjects(o, !(impl_->actor_class && cls->is_a(impl_->actor_class)));
    return o;
}

Object* Runtime::new_bare_object(Class* cls, Object* outer, NameId name) { return impl_->new_object(cls, outer, name); }

void Runtime::for_each_object(const Class* cls, const std::function<void(Object*)>& fn) {
    for (Object& o : impl_->heap)
        if (o.cls && o.cls->is_a(cls)) fn(&o);
}

void Runtime::forget_package_objects(const unreal::Package& pkg) {
    std::erase_if(impl_->objects, [&](const auto& e) { return e.first.pkg == &pkg && !e.second->as_class; });
}

Struct* Runtime::field(const unreal::Package& pkg, unreal::ObjectRef ref) { return impl_->field(pkg, ref); }

Object* Runtime::object_for(const unreal::Package& pkg, unreal::ObjectRef ref) { return impl_->object_for(pkg, ref); }

Property* Runtime::property(const unreal::Package& pkg, unreal::ObjectRef ref) { return impl_->property(pkg, ref); }

void Runtime::register_native(std::string_view class_name, std::string_view function, NativeFn fn) {
    impl_->natives_by_name[to_lower(std::string(class_name) + "." + std::string(function))] = std::move(fn);
}

void Runtime::register_script_override(std::string_view class_name, std::string_view function, NativeFn fn) {
    impl_->overrides_by_name[to_lower(std::string(class_name) + "." + std::string(function))] = std::move(fn);
    impl_->override_cache.clear();
}

void Runtime::register_script_before(std::string_view class_name, std::string_view function, BeforeFn fn) {
    impl_->hooks_by_name[to_lower(std::string(class_name) + "." + std::string(function))].before = std::move(fn);
    impl_->hooks_cache.clear();
}

void Runtime::register_script_after(std::string_view class_name, std::string_view function, NativeFn fn) {
    impl_->hooks_by_name[to_lower(std::string(class_name) + "." + std::string(function))].after = std::move(fn);
    impl_->hooks_cache.clear();
}

const Runtime::ScriptHooks* Runtime::script_hooks(const Function& fn) const {
    if (impl_->hooks_by_name.empty()) return nullptr;
    auto& cache = impl_->hooks_cache;
    Function* key = const_cast<Function*>(&fn);
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    const ScriptHooks* out = nullptr;
    if (fn.owner) {
        auto it = impl_->hooks_by_name.find(to_lower(name_text(fn.owner->name) + "." + name_text(fn.name)));
        if (it != impl_->hooks_by_name.end()) out = &it->second;
    }
    cache[key] = out;
    return out;
}

const NativeFn* Runtime::script_override(const Function& fn) const {
    if (impl_->overrides_by_name.empty()) return nullptr;
    auto& cache = impl_->override_cache;
    Function* key = const_cast<Function*>(&fn);
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    const NativeFn* out = nullptr;
    if (fn.owner) {
        auto it = impl_->overrides_by_name.find(to_lower(name_text(fn.owner->name) + "." + name_text(fn.name)));
        if (it != impl_->overrides_by_name.end()) out = &it->second;
    }
    cache[key] = out;
    return out;
}

Object* Runtime::load_object(std::string_view path, Class* cls) {
    const auto dot = path.find('.');
    if (dot == std::string_view::npos) return nullptr;
    const std::string pkg_name(path.substr(0, dot));
    const std::string inner(path.substr(dot + 1));
    const unreal::Package* pkg = packages_.get(pkg_name);
    if (log && trace.count(intern("load_object"))) log("load_object " + std::string(path) + (pkg ? ": package found" : ": no package"));
    if (!pkg) return nullptr;
    const bool want_class = cls && iequals(name_text(cls->name), "Class");
    // "Package.Name" also finds an object kept in a group, as the original
    // engine does (cutscenes ask for "SoundEffects.he_intro_wind", which is
    // SoundEffects.CutScene.he_intro_wind); exact paths are tried first.
    const bool any_group = inner.find('.') == std::string::npos;
    for (int pass = 0; pass < (any_group ? 2 : 1); ++pass)
    for (std::size_t i = 0; i < pkg->exports().size(); ++i) {
        const auto ref = static_cast<unreal::ObjectRef>(i + 1);
        const bool is_class = pkg->exports()[i].class_ref == 0;
        if (want_class != is_class) continue;
        if (!iequals(pass == 0 ? pkg->object_path(ref) : pkg->object_name(ref), inner)) continue;
        Object* o = impl_->object_for(*pkg, ref);
        if (log && trace.count(intern("load_object")))
            log("load_object " + std::string(path) + ": export " + std::to_string(ref) + " object " + describe(Value::object(o)) +
                " class " + (o && o->cls ? name_text(o->cls->name) : std::string("none")) + " want " + (cls ? cls->path : std::string("any")) + (o && o->cls && cls && o->cls->is_a(cls) ? " (matches)" : " (differs: " + (o && o->cls ? o->cls->path : std::string()) + ")"));
        if (o && cls && !want_class && o->cls && !o->cls->is_a(cls)) continue;
        return o;
    }
    return nullptr;
}

void Runtime::register_iterator(std::string_view class_name, std::string_view function, IteratorFn fn) {
    impl_->iterators_by_name[to_lower(std::string(class_name) + "." + std::string(function))] = std::move(fn);
}

const IteratorFn* Runtime::iterator(const Function& fn) const {
    if (!fn.owner) return nullptr;
    auto it = impl_->iterators_by_name.find(to_lower(name_text(fn.owner->name) + "." + name_text(fn.name)));
    return it == impl_->iterators_by_name.end() ? nullptr : &it->second;
}

const NativeFn* Runtime::native(const Function& fn) const {
    auto& cache = impl_->native_cache;
    Function* key = const_cast<Function*>(&fn);
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    const NativeFn* out = nullptr;
    if (fn.owner) {
        auto it = impl_->natives_by_name.find(to_lower(name_text(fn.owner->name) + "." + name_text(fn.name)));
        if (it != impl_->natives_by_name.end()) out = &it->second;
    }
    cache[key] = out;
    return out;
}

Function* Runtime::native_function(int index) const {
    auto it = impl_->natives_by_index.find(index);
    return it == impl_->natives_by_index.end() ? nullptr : it->second;
}

void Runtime::note_missing_native(const Function& fn) { ++impl_->missing_natives[fn.path]; }

std::vector<std::pair<std::string, std::size_t>> Runtime::missing_natives() const {
    std::vector<std::pair<std::string, std::size_t>> out(impl_->missing_natives.begin(), impl_->missing_natives.end());
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return out;
}

RuntimeStats Runtime::stats() const {
    RuntimeStats s;
    for (const auto& [h, f] : impl_->fields)
        if (dynamic_cast<Class*>(f.get())) ++s.classes;
    s.functions = impl_->functions;
    s.states = impl_->states;
    s.structs = impl_->structs;
    s.objects = impl_->heap.size();
    return s;
}

}  // namespace lapifors::vm
