#pragma once

// Unreal "tagged properties": the self-describing list of property values at
// the start of every serialised object, ending with the name "None".

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "unreal/package.h"

namespace lapifors::unreal {

enum class PropertyType : std::uint8_t {
    Byte = 1, Int = 2, Bool = 3, Float = 4, Object = 5, Name = 6, Delegate = 7, Class = 8,
    Array = 9, Struct = 10, Vector = 11, Rotator = 12, Str = 13, Map = 14, FixedArray = 15,
};

struct Property {
    std::string name;
    PropertyType type{};
    std::string struct_name;  // for Struct
    std::int32_t array_index = 0;
    std::uint32_t size = 0;
    std::size_t value_offset = 0;  // into the export data
    bool bool_value = false;
};

class PropertyList {
public:
    const std::vector<Property>& all() const { return props_; }
    const Property* find(std::string_view name, std::int32_t index = 0) const;

    // Typed accessors; return the fallback when the property is absent.
    std::int32_t get_int(std::string_view name, std::int32_t fallback = 0) const;
    std::uint8_t get_byte(std::string_view name, std::uint8_t fallback = 0) const;
    float get_float(std::string_view name, float fallback = 0) const;
    bool get_bool(std::string_view name, bool fallback = false) const;
    ObjectRef get_object(std::string_view name) const;
    // A struct of three floats (Vector) or three ints (Rotator: pitch, yaw, roll).
    std::array<float, 3> get_vector(std::string_view name, std::array<float, 3> fallback = {}) const;
    std::array<std::int32_t, 3> get_rotator(std::string_view name) const;
    // A Str property (a length-prefixed, NUL-terminated ANSI string).
    std::string get_string(std::string_view name) const;

    // A Struct property's own tagged properties (for structs stored that way).
    std::optional<PropertyList> struct_value(const Package& pkg, std::string_view name, std::int32_t index = 0) const;
    // An Array property of ints (or other 4-byte values).
    std::vector<std::int32_t> int_array(std::string_view name) const;

    // An Array property of object references (compact indexes).
    std::vector<ObjectRef> object_array(std::string_view name) const;

    // For an Array property whose elements are structs: each element's properties.
    std::vector<PropertyList> struct_array(const Package& pkg, std::string_view name) const;

    // Offset just after the terminating "None".
    std::size_t end() const { return end_; }

private:
    friend std::optional<PropertyList> read_properties(const Package&, std::span<const std::uint8_t>,
                                                       std::size_t, std::string&);
    std::vector<Property> props_;
    std::span<const std::uint8_t> data_;
    std::size_t end_ = 0;
};

// Parses properties starting at `offset`.
std::optional<PropertyList> read_properties(const Package& pkg, std::span<const std::uint8_t> data,
                                            std::size_t offset, std::string& error);

// Offset where a non-class export's properties start (after its state frame, if any).
std::optional<std::size_t> skip_object_header(const ExportEntry& e, std::span<const std::uint8_t> data);

}  // namespace lapifors::unreal
