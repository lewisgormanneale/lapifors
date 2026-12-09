#include "unreal/properties.h"

#include <cstring>

#include "platform/text.h"
#include "unreal/archive.h"

namespace lapifors::unreal {

namespace {
constexpr std::uint32_t kRfHasStack = 0x02000000;
constexpr int kMaxProperties = 100000;
}  // namespace

const Property* PropertyList::find(std::string_view name, std::int32_t index) const {
    for (const auto& p : props_) {
        if (p.array_index == index && iequals(p.name, name)) return &p;
    }
    return nullptr;
}

std::int32_t PropertyList::get_int(std::string_view name, std::int32_t fallback) const {
    const Property* p = find(name);
    if (!p || p->size < 4) return fallback;
    std::int32_t v;
    std::memcpy(&v, data_.data() + p->value_offset, 4);
    return v;
}

std::uint8_t PropertyList::get_byte(std::string_view name, std::uint8_t fallback) const {
    const Property* p = find(name);
    if (!p || p->size < 1) return fallback;
    return data_[p->value_offset];
}

float PropertyList::get_float(std::string_view name, float fallback) const {
    const Property* p = find(name);
    if (!p || p->size < 4) return fallback;
    float v;
    std::memcpy(&v, data_.data() + p->value_offset, 4);
    return v;
}

bool PropertyList::get_bool(std::string_view name, bool fallback) const {
    const Property* p = find(name);
    return p ? p->bool_value : fallback;
}

std::string PropertyList::get_string(std::string_view name) const {
    const Property* p = find(name);
    if (!p || p->size == 0 || p->type != PropertyType::Str) return {};
    MemoryByteSource src(data_.subspan(p->value_offset, p->size));
    Archive ar(src);
    const std::int32_t len = ar.compact_index();
    const std::uint64_t start = ar.tell();
    if (!ar.ok() || len <= 0 || start + static_cast<std::uint64_t>(len) > p->size) return {};
    std::string s(reinterpret_cast<const char*>(data_.data() + p->value_offset + start), static_cast<std::size_t>(len));
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

ObjectRef PropertyList::get_object(std::string_view name) const {
    const Property* p = find(name);
    if (!p || p->size == 0) return 0;
    MemoryByteSource src(data_.subspan(p->value_offset, p->size));
    Archive ar(src);
    ObjectRef r = ar.compact_index();
    return ar.ok() ? r : 0;
}

std::array<float, 3> PropertyList::get_vector(std::string_view name, std::array<float, 3> fallback) const {
    const Property* p = find(name);
    if (!p || p->size < 12) return fallback;
    std::array<float, 3> v;
    std::memcpy(v.data(), data_.data() + p->value_offset, 12);
    return v;
}

std::array<std::int32_t, 3> PropertyList::get_rotator(std::string_view name) const {
    const Property* p = find(name);
    std::array<std::int32_t, 3> r{};
    if (p && p->size >= 12) std::memcpy(r.data(), data_.data() + p->value_offset, 12);
    return r;
}

std::optional<PropertyList> PropertyList::struct_value(const Package& pkg, std::string_view name,
                                                       std::int32_t index) const {
    const Property* p = find(name, index);
    if (!p || p->type != PropertyType::Struct) return std::nullopt;
    std::string error;
    auto out = read_properties(pkg, data_.subspan(0, p->value_offset + p->size), p->value_offset, error);
    if (out) out->data_ = data_;
    return out;
}

std::vector<std::int32_t> PropertyList::int_array(std::string_view name) const {
    std::vector<std::int32_t> out;
    const Property* p = find(name);
    if (!p || p->type != PropertyType::Array) return out;
    MemoryByteSource src(data_.subspan(p->value_offset, p->size));
    Archive ar(src);
    const std::int32_t count = ar.compact_index();
    if (!ar.ok() || count < 0 || static_cast<std::uint64_t>(count) * 4 > p->size) return out;
    for (std::int32_t i = 0; i < count; ++i) out.push_back(static_cast<std::int32_t>(ar.u32()));
    if (!ar.ok()) out.clear();
    return out;
}

std::vector<ObjectRef> PropertyList::object_array(std::string_view name) const {
    std::vector<ObjectRef> out;
    const Property* p = find(name);
    if (!p || p->type != PropertyType::Array) return out;
    MemoryByteSource src(data_.subspan(p->value_offset, p->size));
    Archive ar(src);
    const std::int32_t count = ar.compact_index();
    if (!ar.ok() || count < 0 || static_cast<std::uint64_t>(count) > p->size) return out;
    for (std::int32_t i = 0; i < count; ++i) out.push_back(static_cast<ObjectRef>(ar.compact_index()));
    if (!ar.ok()) out.clear();
    return out;
}

std::vector<PropertyList> PropertyList::struct_array(const Package& pkg, std::string_view name) const {
    std::vector<PropertyList> out;
    const Property* p = find(name);
    if (!p || p->type != PropertyType::Array) return out;
    // Count, then each element as its own tagged property list. Parse within the
    // property's bytes so a malformed array cannot run past it.
    auto bytes = data_.subspan(0, p->value_offset + p->size);
    MemoryByteSource src(bytes);
    Archive ar(src);
    ar.seek(p->value_offset);
    std::int32_t count = ar.compact_index();
    std::size_t pos = static_cast<std::size_t>(ar.tell());
    for (std::int32_t i = 0; i < count && ar.ok() && i < 65536; ++i) {
        std::string error;
        auto element = read_properties(pkg, bytes, pos, error);
        if (!element) break;
        pos = element->end();
        element->data_ = data_;
        out.push_back(std::move(*element));
    }
    return out;
}

std::optional<PropertyList> read_properties(const Package& pkg, std::span<const std::uint8_t> data,
                                            std::size_t offset, std::string& error) {
    PropertyList list;
    list.data_ = data;
    MemoryByteSource src(data);
    Archive ar(src);
    ar.seek(offset);
    for (int count = 0; count < kMaxProperties; ++count) {
        // A struct value can stop at the end of its tag's size without the
        // closing None (seen in some map actors' Region); what was read stands.
        if (count > 0 && static_cast<std::size_t>(ar.tell()) == data.size()) {
            list.end_ = data.size();
            return list;
        }
        std::int32_t name_index = ar.compact_index();
        if (!ar.ok() || name_index < 0 || static_cast<std::size_t>(name_index) >= pkg.names().size()) {
            error = "bad property name";
            return std::nullopt;
        }
        const std::string& name = pkg.name(name_index);
        if (iequals(name, "None")) {
            list.end_ = static_cast<std::size_t>(ar.tell());
            return list;
        }
        Property p;
        p.name = name;
        std::uint8_t info = ar.u8();
        p.type = static_cast<PropertyType>(info & 0x0F);
        bool array_bit = info & 0x80;
        if (p.type == PropertyType::Struct) p.struct_name = pkg.name(ar.compact_index());
        switch ((info >> 4) & 0x07) {
            case 0: p.size = 1; break;
            case 1: p.size = 2; break;
            case 2: p.size = 4; break;
            case 3: p.size = 12; break;
            case 4: p.size = 16; break;
            case 5: p.size = ar.u8(); break;
            case 6: p.size = ar.u16(); break;
            case 7: p.size = ar.u32(); break;
        }
        if (p.type == PropertyType::Bool) {
            p.bool_value = array_bit;
            p.size = 0;
        } else if (array_bit) {
            std::uint8_t b = ar.u8();
            if ((b & 0x80) == 0) {
                p.array_index = b;
            } else if ((b & 0xC0) == 0x80) {
                p.array_index = ((b & 0x7F) << 8) | ar.u8();
            } else {
                std::int32_t v = (b & 0x3F) << 24;
                v |= ar.u8() << 16;
                v |= ar.u8() << 8;
                v |= ar.u8();
                p.array_index = v;
            }
        }
        p.value_offset = static_cast<std::size_t>(ar.tell());
        if (!ar.ok() || p.value_offset + p.size > data.size()) {
            error = "property '" + p.name + "' runs past the end of the object";
            return std::nullopt;
        }
        ar.seek(p.value_offset + p.size);
        list.props_.push_back(std::move(p));
    }
    error = "too many properties";
    return std::nullopt;
}

std::optional<std::size_t> skip_object_header(const ExportEntry& e, std::span<const std::uint8_t> data) {
    if (!(e.object_flags & kRfHasStack)) return 0;
    MemoryByteSource src(data);
    Archive ar(src);
    std::int32_t node = ar.compact_index();
    ar.compact_index();  // state node
    ar.u32();            // probe mask (64-bit)
    ar.u32();
    ar.u32();  // latent action
    if (node != 0) ar.compact_index();  // code offset
    if (!ar.ok()) return std::nullopt;
    return static_cast<std::size_t>(ar.tell());
}

}  // namespace lapifors::unreal
