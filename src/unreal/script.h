#pragma once

// UnrealScript as compiled into packages (version 129): classes, states,
// functions, properties, constants and enums, and each function's bytecode
// parsed into expression trees.
//
// Bytecode offsets (jump targets, label tables) count bytes as the original
// engine held the code in memory, where an object or name reference takes 4
// bytes; in the file they are compact indices. Each statement records its
// memory offset so jumps can be resolved, and parsing must end exactly at the
// struct's recorded in-memory script size.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unreal/package.h"

namespace lapifors::unreal {

// Expression tokens (UE2).
enum class Token : std::uint8_t {
    LocalVariable = 0x00, InstanceVariable = 0x01, DefaultVariable = 0x02,
    Return = 0x04, Switch = 0x05, Jump = 0x06, JumpIfNot = 0x07, Stop = 0x08, Assert = 0x09,
    Case = 0x0A, Nothing = 0x0B, LabelTable = 0x0C, GotoLabel = 0x0D, EatString = 0x0E,
    Let = 0x0F, DynArrayElement = 0x10, New = 0x11, ClassContext = 0x12, MetaCast = 0x13,
    LetBool = 0x14, EndParmValue = 0x15, EndFunctionParms = 0x16, Self = 0x17, Skip = 0x18,
    Context = 0x19, ArrayElement = 0x1A, VirtualFunction = 0x1B, FinalFunction = 0x1C,
    IntConst = 0x1D, FloatConst = 0x1E, StringConst = 0x1F, ObjectConst = 0x20, NameConst = 0x21,
    RotationConst = 0x22, VectorConst = 0x23, ByteConst = 0x24, IntZero = 0x25, IntOne = 0x26,
    True = 0x27, False = 0x28, NativeParm = 0x29, NoObject = 0x2A, IntConstByte = 0x2C,
    BoolVariable = 0x2D, DynamicCast = 0x2E, Iterator = 0x2F, IteratorPop = 0x30, IteratorNext = 0x31,
    StructCmpEq = 0x32, StructCmpNe = 0x33, UnicodeStringConst = 0x34, StructMember = 0x36,
    DynArrayLength = 0x37, GlobalFunction = 0x38, PrimitiveCast = 0x39,
    DynArrayInsert = 0x40, DynArrayRemove = 0x41, DelegateFunction = 0x43,
    DelegateProperty = 0x44, LetDelegate = 0x45,
    ExtendedNative = 0x60, FirstNative = 0x70,
};

struct Expr {
    std::uint8_t token = 0;
    std::uint16_t offset = 0;       // in-memory offset of this token
    std::int32_t native = -1;       // native function index for native calls
    std::int32_t i = 0;             // int / byte constants, jump targets, skip sizes, cast type
    std::int32_t i2 = 0;            // second small operand (context size, line)
    std::array<float, 3> f{};       // float, vector constants
    std::array<std::int32_t, 3> r{};  // rotator constants
    ObjectRef object = 0;           // variables, functions, classes, object constants
    std::int32_t name = -1;         // name table index (names, virtual function names)
    std::string str;                // string constants (UTF-8)
    std::vector<std::pair<std::int32_t, std::uint32_t>> labels;  // label table: name, offset
    std::vector<Expr> args;
    // Whoever runs the code may keep what `object` resolves to here (the
    // VM keeps a variable's Property), so it is looked up once.
    mutable const void* resolved = nullptr;
};

struct ScriptStruct {
    ObjectRef super = 0, next = 0;
    ObjectRef script_text = 0, children = 0, cpp_text = 0;
    std::int32_t friendly_name = -1;
    std::int32_t line = 0, text_pos = 0;
    std::uint32_t script_size = 0;  // in-memory bytes
    std::vector<Expr> code;         // top-level statements, in order
};

struct ScriptFunction : ScriptStruct {
    std::uint16_t native = 0;
    std::uint8_t operator_precedence = 0;
    std::uint32_t flags = 0;
    std::uint16_t rep_offset = 0;
};

struct ScriptState : ScriptStruct {
    std::uint64_t probe_mask = 0, ignore_mask = 0;
    std::uint16_t label_table_offset = 0xFFFF;
    std::uint32_t state_flags = 0;
};

struct ClassDependency {
    ObjectRef cls = 0;
    std::uint32_t deep = 0;
    std::uint32_t script_text_crc = 0;
};

struct ScriptClass : ScriptState {
    std::uint32_t class_flags = 0;
    std::array<std::uint8_t, 16> guid{};
    std::vector<ClassDependency> dependencies;
    std::vector<std::int32_t> package_imports;
    ObjectRef within = 0;
    std::int32_t config_name = -1;
    std::vector<std::int32_t> hide_categories;
    std::size_t defaults_offset = 0;  // where default properties start in the export data
};

struct ScriptProperty {
    std::string kind;  // IntProperty, ObjectProperty, ...
    ObjectRef super = 0, next = 0;
    std::int32_t array_dim = 1;
    std::uint32_t flags = 0;
    std::int32_t category = -1;
    std::uint16_t rep_offset = 0;
    ObjectRef inner = 0;   // Byte: enum; Object/Class: class; Struct: struct; Array: inner; Delegate: function
    ObjectRef inner2 = 0;  // Class: meta class; Map: value
    std::int32_t count = 0;  // FixedArray
};

struct ScriptConst {
    ObjectRef next = 0;
    std::string value;
};

struct ScriptEnum {
    ObjectRef next = 0;
    std::vector<std::int32_t> names;
};

constexpr std::uint32_t kFuncNet = 0x00000040;
constexpr std::uint32_t kPropNet = 0x00000020;

std::optional<ScriptFunction> read_script_function(const Package& pkg, ObjectRef ref, std::string& error);
std::optional<ScriptStruct> read_script_struct(const Package& pkg, ObjectRef ref, std::string& error);
std::optional<ScriptState> read_script_state(const Package& pkg, ObjectRef ref, std::string& error);
std::optional<ScriptClass> read_script_class(const Package& pkg, ObjectRef ref, std::string& error);
std::optional<ScriptProperty> read_script_property(const Package& pkg, ObjectRef ref, std::string& error);
std::optional<ScriptConst> read_script_const(const Package& pkg, ObjectRef ref, std::string& error);
std::optional<ScriptEnum> read_script_enum(const Package& pkg, ObjectRef ref, std::string& error);
// TextBuffer: the class's source text, kept by the compiler.
std::optional<std::string> read_text_buffer(const Package& pkg, ObjectRef ref, std::string& error);

}  // namespace lapifors::unreal
