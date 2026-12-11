// Native functions of Core's Object class: operators, maths, strings, names,
// objects and states.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>

#include "platform/paths.h"
#include "platform/text.h"
#include "vm/natives.h"
#include "vm/world.h"

namespace lapifors::vm {

namespace {

using Args = std::vector<Value*>;

float vx(const Value& v, std::size_t i) { return i < v.elems.size() ? v.elems[i].as_float() : 0; }
std::int32_t ri(const Value& v, std::size_t i) { return i < v.elems.size() ? v.elems[i].as_int() : 0; }

Value vec(float x, float y, float z) {
    Value v;
    v.type = ValueType::Struct;
    v.elems = {Value::flt(x), Value::flt(y), Value::flt(z)};
    return v;
}
Value rot(std::int32_t p, std::int32_t y, std::int32_t r) {
    Value v;
    v.type = ValueType::Struct;
    v.elems = {Value::integer(p), Value::integer(y), Value::integer(r)};
    return v;
}

std::mt19937& rng() {
    static std::mt19937 r(12345);
    return r;
}

// Rotation axes for a rotator (Unreal units).
void axes(const Value& r, Value& x, Value& y, Value& z) {
    const float k = 3.14159265358979f / 32768.0f;
    const float sp = std::sin(ri(r, 0) * k), cp = std::cos(ri(r, 0) * k);
    const float sy = std::sin(ri(r, 1) * k), cy = std::cos(ri(r, 1) * k);
    const float sr = std::sin(ri(r, 2) * k), cr = std::cos(ri(r, 2) * k);
    x = vec(cp * cy, cp * sy, sp);
    y = vec(sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp);
    z = vec(-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp);
}

// A file the scripts name relative to the System folder ("..\\System\\credits.txt"),
// matching each part of the path without regard to case.
std::filesystem::path game_file(const std::filesystem::path& system, std::string_view name) {
    std::filesystem::path at = system;
    std::string part;
    const auto step = [&](const std::string& p) {
        if (p.empty() || p == ".") return;
        if (p == "..") {
            at = at.parent_path();
            return;
        }
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(at, ec))
            if (iequals(path_to_utf8(e.path().filename()), p)) {
                at = e.path();
                return;
            }
        at /= path_from_utf8(p);
    };
    for (char c : name) {
        if (c == '\\' || c == '/') {
            step(part);
            part.clear();
        } else {
            part += c;
        }
    }
    step(part);
    return at;
}

// Text file contents as UTF-8 lines: UTF-16LE with a byte order mark, else
// UTF-8 or Latin-1.
std::vector<std::string> text_lines(const std::string& bytes) {
    std::string text;
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) {
        for (std::size_t i = 2; i + 1 < bytes.size(); i += 2) {
            const unsigned cp = static_cast<unsigned char>(bytes[i]) | (static_cast<unsigned char>(bytes[i + 1]) << 8);
            if (cp < 0x80) {
                text += static_cast<char>(cp);
            } else if (cp < 0x800) {
                text += static_cast<char>(0xC0 | (cp >> 6));
                text += static_cast<char>(0x80 | (cp & 0x3F));
            } else {
                text += static_cast<char>(0xE0 | (cp >> 12));
                text += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                text += static_cast<char>(0x80 | (cp & 0x3F));
            }
        }
    } else {
        text = bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0 ? bytes.substr(3) : bytes;
    }
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        start = end + 1;
    }
    return lines;
}

float dot(const Value& a, const Value& b) { return vx(a, 0) * vx(b, 0) + vx(a, 1) * vx(b, 1) + vx(a, 2) * vx(b, 2); }

}  // namespace

void register_core_natives(Runtime& rt) {
    auto reg = [&](const char* name, NativeFn fn) { rt.register_native("Object", name, std::move(fn)); };
    // Copy(Outer): a new object of the same class with the same values.
    reg("Copy", [&rt](Frame&, Object* self, Args& a, Value& r) {
        if (!self || !self->cls) return;
        Object* o = rt.new_object(self->cls, a[0]->o);
        o->props = self->props;
        r = Value::object(o);
    });
    // Script tracing (a debugging switch): kept, but nothing is traced.
    static bool utracing = false;
    reg("SetUTracing", [](Frame&, Object*, Args& a, Value&) { utracing = a[0]->as_bool(); });
    reg("IsUTracing", [](Frame&, Object*, Args&, Value& r) { r = Value::boolean(utracing); });
#define N(name) reg(#name, [&rt](Frame & f, Object * self, Args & a, Value & r)
#define UNUSED (void)f, (void)self, (void)a, (void)r, (void)rt
    // Integers
    N(Add_IntInt) { UNUSED; r = Value::integer(a[0]->i + a[1]->i); });
    N(Subtract_IntInt) { UNUSED; r = Value::integer(a[0]->i - a[1]->i); });
    N(Multiply_IntInt) { UNUSED; r = Value::integer(a[0]->i * a[1]->i); });
    N(Divide_IntInt) { UNUSED; r = Value::integer(a[1]->i ? a[0]->i / a[1]->i : 0); });
    N(Subtract_PreInt) { UNUSED; r = Value::integer(-a[0]->i); });
    N(Complement_PreInt) { UNUSED; r = Value::integer(~a[0]->i); });
    N(LessLess_IntInt) { UNUSED; r = Value::integer(a[0]->i << (a[1]->i & 31)); });
    N(GreaterGreater_IntInt) { UNUSED; r = Value::integer(a[0]->i >> (a[1]->i & 31)); });
    N(GreaterGreaterGreater_IntInt) { UNUSED; r = Value::integer(static_cast<std::int32_t>(static_cast<std::uint32_t>(a[0]->i) >> (a[1]->i & 31))); });
    N(Less_IntInt) { UNUSED; r = Value::boolean(a[0]->i < a[1]->i); });
    N(Greater_IntInt) { UNUSED; r = Value::boolean(a[0]->i > a[1]->i); });
    N(LessEqual_IntInt) { UNUSED; r = Value::boolean(a[0]->i <= a[1]->i); });
    N(GreaterEqual_IntInt) { UNUSED; r = Value::boolean(a[0]->i >= a[1]->i); });
    N(EqualEqual_IntInt) { UNUSED; r = Value::boolean(a[0]->i == a[1]->i); });
    N(NotEqual_IntInt) { UNUSED; r = Value::boolean(a[0]->i != a[1]->i); });
    N(And_IntInt) { UNUSED; r = Value::integer(a[0]->i & a[1]->i); });
    N(Xor_IntInt) { UNUSED; r = Value::integer(a[0]->i ^ a[1]->i); });
    N(Or_IntInt) { UNUSED; r = Value::integer(a[0]->i | a[1]->i); });
    N(MultiplyEqual_IntFloat) { UNUSED; a[0]->i = static_cast<std::int32_t>(a[0]->i * a[1]->f); r = Value::integer(a[0]->i); });
    N(DivideEqual_IntFloat) { UNUSED; a[0]->i = a[1]->f != 0 ? static_cast<std::int32_t>(a[0]->i / a[1]->f) : 0; r = Value::integer(a[0]->i); });
    N(AddEqual_IntInt) { UNUSED; a[0]->i += a[1]->i; r = Value::integer(a[0]->i); });
    N(SubtractEqual_IntInt) { UNUSED; a[0]->i -= a[1]->i; r = Value::integer(a[0]->i); });
    N(AddAdd_PreInt) { UNUSED; r = Value::integer(++a[0]->i); });
    N(SubtractSubtract_PreInt) { UNUSED; r = Value::integer(--a[0]->i); });
    N(AddAdd_Int) { UNUSED; r = Value::integer(a[0]->i++); });
    N(SubtractSubtract_Int) { UNUSED; r = Value::integer(a[0]->i--); });
    N(Rand) { UNUSED; r = Value::integer(a[0]->i > 0 ? static_cast<std::int32_t>(rng()() % static_cast<unsigned>(a[0]->i)) : 0); });
    N(Min) { UNUSED; r = Value::integer(std::min(a[0]->i, a[1]->i)); });
    N(Max) { UNUSED; r = Value::integer(std::max(a[0]->i, a[1]->i)); });
    N(Clamp) { UNUSED; r = Value::integer(std::max(a[1]->i, std::min(a[2]->i, a[0]->i))); });
    // Bytes
    N(MultiplyEqual_ByteByte) { UNUSED; a[0]->i = (a[0]->i * a[1]->i) & 0xFF; r = Value::byte(static_cast<std::uint8_t>(a[0]->i)); });
    N(DivideEqual_ByteByte) { UNUSED; a[0]->i = a[1]->i ? (a[0]->i / a[1]->i) & 0xFF : 0; r = Value::byte(static_cast<std::uint8_t>(a[0]->i)); });
    N(AddEqual_ByteByte) { UNUSED; a[0]->i = (a[0]->i + a[1]->i) & 0xFF; r = Value::byte(static_cast<std::uint8_t>(a[0]->i)); });
    N(SubtractEqual_ByteByte) { UNUSED; a[0]->i = (a[0]->i - a[1]->i) & 0xFF; r = Value::byte(static_cast<std::uint8_t>(a[0]->i)); });
    N(AddAdd_PreByte) { UNUSED; a[0]->i = (a[0]->i + 1) & 0xFF; r = Value::byte(static_cast<std::uint8_t>(a[0]->i)); });
    N(SubtractSubtract_PreByte) { UNUSED; a[0]->i = (a[0]->i - 1) & 0xFF; r = Value::byte(static_cast<std::uint8_t>(a[0]->i)); });
    N(AddAdd_Byte) { UNUSED; r = Value::byte(static_cast<std::uint8_t>(a[0]->i)); a[0]->i = (a[0]->i + 1) & 0xFF; });
    N(SubtractSubtract_Byte) { UNUSED; r = Value::byte(static_cast<std::uint8_t>(a[0]->i)); a[0]->i = (a[0]->i - 1) & 0xFF; });
    // Booleans
    N(Not_PreBool) { UNUSED; r = Value::boolean(!a[0]->as_bool()); });
    N(AndAnd_BoolBool) { UNUSED; r = Value::boolean(a[0]->as_bool() && a[1]->as_bool()); });
    N(OrOr_BoolBool) { UNUSED; r = Value::boolean(a[0]->as_bool() || a[1]->as_bool()); });
    N(XorXor_BoolBool) { UNUSED; r = Value::boolean(a[0]->as_bool() != a[1]->as_bool()); });
    N(EqualEqual_BoolBool) { UNUSED; r = Value::boolean(a[0]->as_bool() == a[1]->as_bool()); });
    N(NotEqual_BoolBool) { UNUSED; r = Value::boolean(a[0]->as_bool() != a[1]->as_bool()); });
    // Floats
    N(Subtract_PreFloat) { UNUSED; r = Value::flt(-a[0]->f); });
    N(MultiplyMultiply_FloatFloat) { UNUSED; r = Value::flt(std::pow(a[0]->f, a[1]->f)); });
    N(Multiply_FloatFloat) { UNUSED; r = Value::flt(a[0]->f * a[1]->f); });
    N(Divide_FloatFloat) { UNUSED; r = Value::flt(a[1]->f != 0 ? a[0]->f / a[1]->f : 0); });
    N(Percent_FloatFloat) { UNUSED; r = Value::flt(a[1]->f != 0 ? std::fmod(a[0]->f, a[1]->f) : 0); });
    N(Add_FloatFloat) { UNUSED; r = Value::flt(a[0]->f + a[1]->f); });
    N(Subtract_FloatFloat) { UNUSED; r = Value::flt(a[0]->f - a[1]->f); });
    N(Less_FloatFloat) { UNUSED; r = Value::boolean(a[0]->f < a[1]->f); });
    N(Greater_FloatFloat) { UNUSED; r = Value::boolean(a[0]->f > a[1]->f); });
    N(LessEqual_FloatFloat) { UNUSED; r = Value::boolean(a[0]->f <= a[1]->f); });
    N(GreaterEqual_FloatFloat) { UNUSED; r = Value::boolean(a[0]->f >= a[1]->f); });
    N(EqualEqual_FloatFloat) { UNUSED; r = Value::boolean(a[0]->f == a[1]->f); });
    N(NotEqual_FloatFloat) { UNUSED; r = Value::boolean(a[0]->f != a[1]->f); });
    N(ComplementEqual_FloatFloat) { UNUSED; r = Value::boolean(std::fabs(a[0]->f - a[1]->f) < 0.0001f); });
    N(MultiplyEqual_FloatFloat) { UNUSED; a[0]->f *= a[1]->f; r = Value::flt(a[0]->f); });
    N(DivideEqual_FloatFloat) { UNUSED; if (a[1]->f != 0) a[0]->f /= a[1]->f; r = Value::flt(a[0]->f); });
    N(AddEqual_FloatFloat) { UNUSED; a[0]->f += a[1]->f; r = Value::flt(a[0]->f); });
    N(SubtractEqual_FloatFloat) { UNUSED; a[0]->f -= a[1]->f; r = Value::flt(a[0]->f); });
    N(Abs) { UNUSED; r = Value::flt(std::fabs(a[0]->f)); });
    N(Sin) { UNUSED; r = Value::flt(std::sin(a[0]->f)); });
    N(Cos) { UNUSED; r = Value::flt(std::cos(a[0]->f)); });
    N(Tan) { UNUSED; r = Value::flt(std::tan(a[0]->f)); });
    N(Asin) { UNUSED; r = Value::flt(std::asin(a[0]->f)); });
    N(Acos) { UNUSED; r = Value::flt(std::acos(a[0]->f)); });
    N(Atan) { UNUSED; r = Value::flt(std::atan2(a[0]->f, a.size() > 1 ? a[1]->f : 1.0f)); });
    N(Exp) { UNUSED; r = Value::flt(std::exp(a[0]->f)); });
    N(Loge) { UNUSED; r = Value::flt(a[0]->f > 0 ? std::log(a[0]->f) : 0); });
    N(Sqrt) { UNUSED; r = Value::flt(a[0]->f > 0 ? std::sqrt(a[0]->f) : 0); });
    N(Square) { UNUSED; r = Value::flt(a[0]->f * a[0]->f); });
    N(FRand) { UNUSED; r = Value::flt(std::uniform_real_distribution<float>(0, 1)(rng())); });
    N(FMin) { UNUSED; r = Value::flt(std::min(a[0]->f, a[1]->f)); });
    N(FMax) { UNUSED; r = Value::flt(std::max(a[0]->f, a[1]->f)); });
    N(FClamp) { UNUSED; r = Value::flt(std::max(a[1]->f, std::min(a[2]->f, a[0]->f))); });
    N(Lerp) { UNUSED; r = Value::flt(a[1]->f + (a[2]->f - a[1]->f) * a[0]->f); });
    N(Smerp) {
        UNUSED;
        const float t = a[0]->f;
        r = Value::flt(a[1]->f + (a[2]->f - a[1]->f) * (3 * t * t - 2 * t * t * t));
    });
    // Vectors
    N(Subtract_PreVector) { UNUSED; r = vec(-vx(*a[0], 0), -vx(*a[0], 1), -vx(*a[0], 2)); });
    N(Multiply_VectorFloat) { UNUSED; r = vec(vx(*a[0], 0) * a[1]->f, vx(*a[0], 1) * a[1]->f, vx(*a[0], 2) * a[1]->f); });
    N(Multiply_FloatVector) { UNUSED; r = vec(vx(*a[1], 0) * a[0]->f, vx(*a[1], 1) * a[0]->f, vx(*a[1], 2) * a[0]->f); });
    N(Multiply_VectorVector) { UNUSED; r = vec(vx(*a[0], 0) * vx(*a[1], 0), vx(*a[0], 1) * vx(*a[1], 1), vx(*a[0], 2) * vx(*a[1], 2)); });
    N(Divide_VectorFloat) {
        UNUSED;
        const float d = a[1]->f != 0 ? a[1]->f : 1;
        r = vec(vx(*a[0], 0) / d, vx(*a[0], 1) / d, vx(*a[0], 2) / d);
    });
    N(Add_VectorVector) { UNUSED; r = vec(vx(*a[0], 0) + vx(*a[1], 0), vx(*a[0], 1) + vx(*a[1], 1), vx(*a[0], 2) + vx(*a[1], 2)); });
    N(Subtract_VectorVector) { UNUSED; r = vec(vx(*a[0], 0) - vx(*a[1], 0), vx(*a[0], 1) - vx(*a[1], 1), vx(*a[0], 2) - vx(*a[1], 2)); });
    N(EqualEqual_VectorVector) { UNUSED; r = Value::boolean(vx(*a[0], 0) == vx(*a[1], 0) && vx(*a[0], 1) == vx(*a[1], 1) && vx(*a[0], 2) == vx(*a[1], 2)); });
    N(NotEqual_VectorVector) { UNUSED; r = Value::boolean(!(vx(*a[0], 0) == vx(*a[1], 0) && vx(*a[0], 1) == vx(*a[1], 1) && vx(*a[0], 2) == vx(*a[1], 2))); });
    N(Dot_VectorVector) { UNUSED; r = Value::flt(dot(*a[0], *a[1])); });
    N(Cross_VectorVector) {
        UNUSED;
        const Value &p = *a[0], &q = *a[1];
        r = vec(vx(p, 1) * vx(q, 2) - vx(p, 2) * vx(q, 1), vx(p, 2) * vx(q, 0) - vx(p, 0) * vx(q, 2), vx(p, 0) * vx(q, 1) - vx(p, 1) * vx(q, 0));
    });
    N(MultiplyEqual_VectorFloat) { UNUSED; for (auto& e : a[0]->elems) e.f *= a[1]->f; r = *a[0]; });
    N(MultiplyEqual_VectorVector) { UNUSED; for (std::size_t i = 0; i < 3 && i < a[0]->elems.size(); ++i) a[0]->elems[i].f *= vx(*a[1], i); r = *a[0]; });
    N(DivideEqual_VectorFloat) { UNUSED; if (a[1]->f != 0) for (auto& e : a[0]->elems) e.f /= a[1]->f; r = *a[0]; });
    N(AddEqual_VectorVector) { UNUSED; for (std::size_t i = 0; i < 3 && i < a[0]->elems.size(); ++i) a[0]->elems[i].f += vx(*a[1], i); r = *a[0]; });
    N(SubtractEqual_VectorVector) { UNUSED; for (std::size_t i = 0; i < 3 && i < a[0]->elems.size(); ++i) a[0]->elems[i].f -= vx(*a[1], i); r = *a[0]; });
    N(VSize) { UNUSED; r = Value::flt(std::sqrt(dot(*a[0], *a[0]))); });
    N(Normal) {
        UNUSED;
        const float l = std::sqrt(dot(*a[0], *a[0]));
        r = l > 0 ? vec(vx(*a[0], 0) / l, vx(*a[0], 1) / l, vx(*a[0], 2) / l) : vec(0, 0, 0);
    });
    N(VRand) {
        UNUSED;
        std::uniform_real_distribution<float> d(-1, 1);
        float x, y, z, l;
        do {
            x = d(rng()); y = d(rng()); z = d(rng());
            l = x * x + y * y + z * z;
        } while (l > 1 || l < 0.0001f);
        l = std::sqrt(l);
        r = vec(x / l, y / l, z / l);
    });
    N(MirrorVectorByNormal) {
        UNUSED;
        const float d = 2 * dot(*a[0], *a[1]);
        r = vec(vx(*a[0], 0) - d * vx(*a[1], 0), vx(*a[0], 1) - d * vx(*a[1], 1), vx(*a[0], 2) - d * vx(*a[1], 2));
    });
    N(GetAxes) { UNUSED; axes(*a[0], *a[1], *a[2], *a[3]); });
    N(GetUnAxes) {
        UNUSED;
        Value x, y, z;
        axes(*a[0], x, y, z);
        *a[1] = vec(vx(x, 0), vx(y, 0), vx(z, 0));
        *a[2] = vec(vx(x, 1), vx(y, 1), vx(z, 1));
        *a[3] = vec(vx(x, 2), vx(y, 2), vx(z, 2));
    });
    N(LessLess_VectorRotator) {  // vector rotated by the inverse of the rotator
        UNUSED;
        Value x, y, z;
        axes(*a[1], x, y, z);
        r = vec(dot(*a[0], x), dot(*a[0], y), dot(*a[0], z));
    });
    N(GreaterGreater_VectorRotator) {
        UNUSED;
        Value x, y, z;
        axes(*a[1], x, y, z);
        const Value& v = *a[0];
        r = vec(vx(v, 0) * vx(x, 0) + vx(v, 1) * vx(y, 0) + vx(v, 2) * vx(z, 0),
                vx(v, 0) * vx(x, 1) + vx(v, 1) * vx(y, 1) + vx(v, 2) * vx(z, 1),
                vx(v, 0) * vx(x, 2) + vx(v, 1) * vx(y, 2) + vx(v, 2) * vx(z, 2));
    });
    // Rotators
    N(EqualEqual_RotatorRotator) { UNUSED; r = Value::boolean(ri(*a[0], 0) == ri(*a[1], 0) && ri(*a[0], 1) == ri(*a[1], 1) && ri(*a[0], 2) == ri(*a[1], 2)); });
    N(NotEqual_RotatorRotator) { UNUSED; r = Value::boolean(!(ri(*a[0], 0) == ri(*a[1], 0) && ri(*a[0], 1) == ri(*a[1], 1) && ri(*a[0], 2) == ri(*a[1], 2))); });
    N(Multiply_RotatorFloat) { UNUSED; r = rot(static_cast<std::int32_t>(ri(*a[0], 0) * a[1]->f), static_cast<std::int32_t>(ri(*a[0], 1) * a[1]->f), static_cast<std::int32_t>(ri(*a[0], 2) * a[1]->f)); });
    N(Multiply_FloatRotator) { UNUSED; r = rot(static_cast<std::int32_t>(ri(*a[1], 0) * a[0]->f), static_cast<std::int32_t>(ri(*a[1], 1) * a[0]->f), static_cast<std::int32_t>(ri(*a[1], 2) * a[0]->f)); });
    N(Divide_RotatorFloat) {
        UNUSED;
        const float d = a[1]->f != 0 ? a[1]->f : 1;
        r = rot(static_cast<std::int32_t>(ri(*a[0], 0) / d), static_cast<std::int32_t>(ri(*a[0], 1) / d), static_cast<std::int32_t>(ri(*a[0], 2) / d));
    });
    N(MultiplyEqual_RotatorFloat) { UNUSED; for (auto& e : a[0]->elems) e.i = static_cast<std::int32_t>(e.i * a[1]->f); r = *a[0]; });
    N(DivideEqual_RotatorFloat) { UNUSED; if (a[1]->f != 0) for (auto& e : a[0]->elems) e.i = static_cast<std::int32_t>(e.i / a[1]->f); r = *a[0]; });
    N(Add_RotatorRotator) { UNUSED; r = rot(ri(*a[0], 0) + ri(*a[1], 0), ri(*a[0], 1) + ri(*a[1], 1), ri(*a[0], 2) + ri(*a[1], 2)); });
    N(Subtract_RotatorRotator) { UNUSED; r = rot(ri(*a[0], 0) - ri(*a[1], 0), ri(*a[0], 1) - ri(*a[1], 1), ri(*a[0], 2) - ri(*a[1], 2)); });
    N(AddEqual_RotatorRotator) { UNUSED; for (std::size_t i = 0; i < 3 && i < a[0]->elems.size(); ++i) a[0]->elems[i].i += ri(*a[1], i); r = *a[0]; });
    N(SubtractEqual_RotatorRotator) { UNUSED; for (std::size_t i = 0; i < 3 && i < a[0]->elems.size(); ++i) a[0]->elems[i].i -= ri(*a[1], i); r = *a[0]; });
    N(RotRand) {
        UNUSED;
        r = rot(static_cast<std::int32_t>(rng()() & 0xFFFF), static_cast<std::int32_t>(rng()() & 0xFFFF),
                a.size() > 0 && a[0]->as_bool() ? static_cast<std::int32_t>(rng()() & 0xFFFF) : 0);
    });
    N(ClockwiseFrom_IntInt) {
        UNUSED;
        const std::int32_t d = (a[0]->i - a[1]->i) & 0xFFFF;
        r = Value::boolean(d > 0 && d < 32768);
    });
    N(Normalize) {
        UNUSED;
        Value v = *a[0];
        for (auto& e : v.elems) {
            e.i &= 0xFFFF;
            if (e.i > 32767) e.i -= 65536;
        }
        r = v;
    });
    // Strings
    N(Concat_StrStr) { UNUSED; r = Value::string(a[0]->s + a[1]->s); });
    N(At_StrStr) { UNUSED; r = Value::string(a[0]->s + " " + a[1]->s); });
    N(Less_StrStr) { UNUSED; r = Value::boolean(a[0]->s < a[1]->s); });
    N(Greater_StrStr) { UNUSED; r = Value::boolean(a[0]->s > a[1]->s); });
    N(LessEqual_StrStr) { UNUSED; r = Value::boolean(a[0]->s <= a[1]->s); });
    N(GreaterEqual_StrStr) { UNUSED; r = Value::boolean(a[0]->s >= a[1]->s); });
    N(EqualEqual_StrStr) { UNUSED; r = Value::boolean(a[0]->s == a[1]->s); });
    N(NotEqual_StrStr) { UNUSED; r = Value::boolean(a[0]->s != a[1]->s); });
    N(ComplementEqual_StrStr) { UNUSED; r = Value::boolean(iequals(a[0]->s, a[1]->s)); });
    N(Len) { UNUSED; r = Value::integer(static_cast<std::int32_t>(a[0]->s.size())); });
    N(InStr) {
        UNUSED;
        auto p = a[0]->s.find(a[1]->s);
        r = Value::integer(p == std::string::npos ? -1 : static_cast<std::int32_t>(p));
    });
    N(Mid) {
        UNUSED;
        const std::int32_t len = static_cast<std::int32_t>(a[0]->s.size());
        std::int32_t start = std::clamp(a[1]->i, 0, len);
        const std::int32_t count = (f.omitted & 4) || a.size() < 3 ? len : a[2]->i;
        r = Value::string(a[0]->s.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(std::max(0, count))));
    });
    N(Left) { UNUSED; r = Value::string(a[0]->s.substr(0, static_cast<std::size_t>(std::max(0, a[1]->i)))); });
    N(Right) {
        UNUSED;
        const std::size_t n = static_cast<std::size_t>(std::max(0, a[1]->i));
        r = Value::string(n >= a[0]->s.size() ? a[0]->s : a[0]->s.substr(a[0]->s.size() - n));
    });
    N(Caps) {
        UNUSED;
        std::string s = a[0]->s;
        for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        r = Value::string(s);
    });
    N(Chr) {
        UNUSED;
        std::string s;
        append_utf8(s, static_cast<char32_t>(a[0]->i));
        r = Value::string(s);
    });
    N(Asc) { UNUSED; r = Value::integer(a[0]->s.empty() ? 0 : static_cast<unsigned char>(a[0]->s[0])); });
    // Names and objects
    N(EqualEqual_NameName) { UNUSED; r = Value::boolean(a[0]->i == a[1]->i); });
    N(NotEqual_NameName) { UNUSED; r = Value::boolean(a[0]->i != a[1]->i); });
    N(EqualEqual_ObjectObject) { UNUSED; r = Value::boolean(a[0]->o == a[1]->o); });
    N(NotEqual_ObjectObject) { UNUSED; r = Value::boolean(a[0]->o != a[1]->o); });
    N(IsA) {
        UNUSED;
        bool yes = false;
        for (Class* c = self ? (self->as_class ? self->as_class : self->cls) : nullptr; c && !yes; c = c->super_class)
            yes = c->name == a[0]->i;
        r = Value::boolean(yes);
    });
    N(ClassIsChildOf) {
        UNUSED;
        r = Value::boolean(a[0]->o && a[1]->o && a[0]->o->as_class && a[1]->o->as_class && a[0]->o->as_class->is_a(a[1]->o->as_class));
    });
    N(Log) {
        UNUSED;
        if (rt.log) rt.log((a.size() > 1 && a[1]->type == ValueType::Name && a[1]->i ? name_text(a[1]->i) : std::string("ScriptLog")) + ": " + a[0]->s);
    });
    N(Warn) { UNUSED; if (rt.log) rt.log("ScriptWarning: " + a[0]->s); });
    // States
    // GotoState(, 'Label') (the state left out, not None) stays in the
    // current state and jumps to the label, as Mover.MakeGroupReturn does.
    N(GotoState) {
        UNUSED;
        NameId state = a.empty() ? 0 : a[0]->i;
        if ((a.empty() || (f.omitted & 1)) && self && self->state) state = self->state->name;
        rt.goto_state(self, state, a.size() > 1 && !(f.omitted & 2) ? a[1]->i : 0);
    });
    N(IsInState) {
        UNUSED;
        bool yes = false;
        for (Struct* s = self ? self->state : nullptr; s && !yes; s = s->super) yes = s->name == a[0]->i;
        r = Value::boolean(yes);
    });
    N(GetStateName) { UNUSED; r = Value::name(self && self->state ? self->state->name : 0); });
    // Enable/Disable(ProbeName): switch an engine event on or off for this
    // object until its next state change (Disable('Tick'), Disable('SeePlayer')).
    N(Enable) {
        UNUSED;
        if (self) std::erase(self->disabled_probes, static_cast<NameId>(a[0]->i));
    });
    N(DynamicLoadObject) {
        UNUSED;
        r = Value::object(rt.load_object(a[0]->s, a[1]->o ? a[1]->o->as_class : nullptr));
        if (!r.o && !(a.size() > 2 && a[2]->as_bool()) && rt.log) rt.log("DynamicLoadObject: cannot load " + a[0]->s);
    });
    N(FindObject) { UNUSED; r = Value::object(rt.load_object(a[0]->s, a[1]->o ? a[1]->o->as_class : nullptr)); });
    N(Disable) {
        UNUSED;
        const NameId n = static_cast<NameId>(a[0]->i);
        if (self && n && self->probing(n)) self->disabled_probes.push_back(n);
    });
    // Configuration and localization
    N(Localize) { UNUSED; r = Value::string(rt.localize(a[0]->s, a[1]->s, a[2]->s)); });
    // KW's: a text file's lines into a string array (the credits).
    N(LoadStringArray) {
        UNUSED;
        std::ifstream in(game_file(rt.system_dir(), a[1]->s), std::ios::binary);
        Value& out = *a[0];
        out.type = ValueType::Array;
        out.elems.clear();
        if (!in) {
            r = Value::string("cannot open " + a[1]->s);
            return;
        }
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        for (auto& line : text_lines(bytes)) out.elems.push_back(Value::string(std::move(line)));
        r = Value::string("");
    });
    N(SaveStringArray) { UNUSED; r = Value::string(""); });
    N(GetLanguage) { UNUSED; r = Value::string(rt.language); });
    N(GetIniEntry) { UNUSED; r = Value::string(rt.localize(a[0]->s, a[1]->s, a[2]->s)); });
    N(NeedSAPFont) { UNUSED; r = Value::boolean(false); });
    // Saved games are Lapifors' own files (see save_game.cpp), one per slot.
    N(KWDeleteSaveGame) {
        UNUSED;
        if (!rt.save_dir.empty() && !is_inside_lapifors_repo(rt.save_dir))
            queue_save_file_work([file = rt.save_file(a[0]->as_int())] {
                std::error_code ec;
                std::filesystem::remove(file, ec);
                return std::string();
            });
    });
    // Saving settings comes with Lapifors' own settings file; until then changes
    // last for the session.
    N(SaveConfig) { UNUSED; });
    N(StaticSaveConfig) { UNUSED; });
    N(ResetConfig) { UNUSED; });
    N(GetPropertyText) {
        UNUSED;
        if (!self || !self->cls) return;
        if (Property* p = self->cls->find_property(intern(a[0]->s)))
            r = Value::string(rt.describe(self->props[static_cast<std::size_t>(p->slot)]));
    });
    N(SetPropertyText) {
        UNUSED;
        if (!self || !self->cls) return;
        if (Property* p = self->cls->find_property(intern(a[0]->s)))
            rt.import_text(*p, a[1]->s, self->props[static_cast<std::size_t>(p->slot)]);
    });
    N(GetEnum) {
        UNUSED;
        r = Value::name(0);
        if (const Enum* e = rt.enum_for(a[0]->o))
            if (a[1]->i >= 0 && static_cast<std::size_t>(a[1]->i) < e->values.size()) r = Value::name(e->values[static_cast<std::size_t>(a[1]->i)]);
    });
    N(GetLastStateName) { UNUSED; r = Value::name(self && self->state ? self->state->name : 0); });
#undef N
#undef UNUSED
}

}  // namespace lapifors::vm
