#pragma once

// Values the UnrealScript VM works with: one type covers every property kind.
// Structs hold their members in `elems` (in the struct's slot order) and
// dynamic arrays their elements; both copy by value, as in UnrealScript.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace lapifors::vm {

struct Object;
using NameId = std::int32_t;  // index into the global name table (see names.h); 0 is None

enum class ValueType : std::uint8_t { None, Byte, Int, Bool, Float, Name, String, Object, Struct, Array, Delegate };

struct Value {
    ValueType type = ValueType::None;
    std::int32_t i = 0;     // Byte, Int, Bool (0/1), Name (NameId), Delegate (function NameId)
    float f = 0;            // Float
    Object* o = nullptr;    // Object (also class references), Delegate target
    std::string s;          // String
    std::vector<Value> elems;  // Struct members, Array elements

    static Value byte(std::uint8_t v) { Value x; x.type = ValueType::Byte; x.i = v; return x; }
    static Value integer(std::int32_t v) { Value x; x.type = ValueType::Int; x.i = v; return x; }
    static Value boolean(bool v) { Value x; x.type = ValueType::Bool; x.i = v ? 1 : 0; return x; }
    static Value flt(float v) { Value x; x.type = ValueType::Float; x.f = v; return x; }
    static Value name(NameId v) { Value x; x.type = ValueType::Name; x.i = v; return x; }
    static Value string(std::string v) { Value x; x.type = ValueType::String; x.s = std::move(v); return x; }
    static Value object(Object* v) { Value x; x.type = ValueType::Object; x.o = v; return x; }

    bool as_bool() const { return type == ValueType::Float ? f != 0 : (type == ValueType::Object ? o != nullptr : i != 0); }
    std::int32_t as_int() const { return type == ValueType::Float ? static_cast<std::int32_t>(f) : i; }
    float as_float() const { return type == ValueType::Float ? f : static_cast<float>(i); }
};

// A vector struct value (X, Y, Z) as floats; members it lacks read as 0.
inline std::array<float, 3> vec_of(const Value& v) {
    std::array<float, 3> out{};
    for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
    return out;
}

// Writes X, Y, Z into a vector struct value (left alone without 3 members).
inline void set_vec(Value& v, const std::array<float, 3>& x) {
    if (v.elems.size() < 3) return;
    for (std::size_t i = 0; i < 3; ++i) v.elems[i] = Value::flt(x[i]);
}

}  // namespace lapifors::vm
