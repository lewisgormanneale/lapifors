#include "vm/runtime.h"

#include <cstring>
#include <deque>
#include <stdexcept>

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
    std::map<Function*, const NativeFn*> native_cache;
    std::size_t functions = 0, states = 0, structs = 0;

    explicit Impl(Runtime& r) : rt(r) {}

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
            case PropKind::Object:
                p->cls = as_class(field(pkg, sp->inner));
                break;
            case PropKind::Class:
                p->cls = as_class(field(pkg, sp->inner2));
                break;
            case PropKind::Struct:
                p->struct_type = dynamic_cast<ScriptStructType*>(field(pkg, sp->inner));
                break;
            case PropKind::Array:
                if (sp->inner) p->inner = make_property(pkg, sp->inner);
                break;
            case PropKind::Delegate:
                p->delegate_sig = dynamic_cast<Function*>(field(pkg, sp->inner));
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
        if (data.super) s->super = field(pkg, data.super);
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
            if (c->super_class) {
                c->properties = c->super_class->properties;
                c->num_slots = c->super_class->num_slots;
                c->all_functions = c->super_class->all_functions;
                c->all_states = c->super_class->all_states;
            }
        }
        link_children(pkg, data->children, *c, c, nullptr);
        set_code(*c, pkg, data->code);
        for (const auto& [n, f] : c->functions) c->all_functions[n] = f;
        for (const auto& [n, s] : c->states) c->all_states[n] = s;
        if (data->within) c->within = as_class(field(pkg, data->within));
        // Defaults: the super class's, then this class's own.
        c->defaults = new_object(c, nullptr, intern("Default__" + pkg.object_name(ref)), /*apply_defaults=*/false);
        if (c->super_class && c->super_class->defaults)
            for (std::size_t i = 0; i < c->super_class->defaults->props.size(); ++i)
                c->defaults->props[i] = c->super_class->defaults->props[i];
        std::vector<std::uint8_t> bytes;
        pkg.read_export_data(pkg.exports()[static_cast<std::size_t>(ref - 1)], bytes);
        apply_tagged(pkg, bytes, data->defaults_offset, *c, c->defaults->props);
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

    Object* new_object(Class* cls, Object* outer, NameId name, bool apply_defaults = true) {
        heap.emplace_back();
        Object* o = &heap.back();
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
        }
        return o;
    }

    // An object referenced from script: a class, or an asset loaded lazily.
    Object* object_for(const Package& pkg, ObjectRef ref) {
        if (!ref) return nullptr;
        ObjectHandle h = rt.packages_.resolve(pkg, ref);
        if (!h) return nullptr;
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
            o = new_object(nullptr, nullptr, intern(h.pkg->object_name(h.ref)), false);
            o->cls = c;
            o->source = h;
        }
        objects[h] = o;
        return o;
    }
};

Runtime::Runtime(std::filesystem::path system)
    : impl_(std::make_unique<Impl>(*this)), packages_(system.parent_path()) {}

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

Object* Runtime::new_object(Class* cls, Object* outer, NameId name) { return impl_->new_object(cls, outer, name); }

Struct* Runtime::field(const unreal::Package& pkg, unreal::ObjectRef ref) { return impl_->field(pkg, ref); }

Object* Runtime::object_for(const unreal::Package& pkg, unreal::ObjectRef ref) { return impl_->object_for(pkg, ref); }

Property* Runtime::property(const unreal::Package& pkg, unreal::ObjectRef ref) { return impl_->property(pkg, ref); }

void Runtime::register_native(std::string_view class_name, std::string_view function, NativeFn fn) {
    impl_->natives_by_name[to_lower(std::string(class_name) + "." + std::string(function))] = std::move(fn);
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
