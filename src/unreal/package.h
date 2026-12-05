#pragma once

// Reader for Unreal Engine 1/2 package files (.u, .unr, .utx, .usx, .ukx, .uax, ...):
// the header, name table, import table and export table. Object data itself is
// read later, by the systems that understand each class.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "import/byte_source.h"

namespace lapifors::unreal {

constexpr std::uint32_t kPackageTag = 0x9E2A83C1;

// Object references in tables: > 0 is export (ref - 1), < 0 is import (-ref - 1), 0 is none.
using ObjectRef = std::int32_t;

struct NameEntry {
    std::string text;  // UTF-8
    std::uint32_t flags = 0;
};

struct ImportEntry {
    std::int32_t class_package = 0;  // name index
    std::int32_t class_name = 0;     // name index
    ObjectRef outer = 0;
    std::int32_t object_name = 0;    // name index
};

struct ExportEntry {
    ObjectRef class_ref = 0;  // 0 means the object is itself a class
    ObjectRef super_ref = 0;
    ObjectRef outer = 0;
    std::int32_t object_name = 0;
    std::uint32_t object_flags = 0;
    std::int32_t serial_size = 0;
    std::int32_t serial_offset = 0;
};

struct Generation {
    std::uint32_t export_count = 0;
    std::uint32_t name_count = 0;
};

struct PackageHeader {
    std::uint16_t file_version = 0;
    std::uint16_t licensee_version = 0;
    std::uint32_t package_flags = 0;
    std::uint32_t name_count = 0, name_offset = 0;
    std::uint32_t export_count = 0, export_offset = 0;
    std::uint32_t import_count = 0, import_offset = 0;
    std::uint8_t guid[16] = {};
    std::vector<Generation> generations;
};

class Package {
public:
    static std::optional<Package> open(const std::filesystem::path& path, std::string& error);
    static std::optional<Package> read(std::shared_ptr<ByteSource> source, std::string& error);

    const PackageHeader& header() const { return header_; }
    const std::vector<NameEntry>& names() const { return names_; }
    const std::vector<ImportEntry>& imports() const { return imports_; }
    const std::vector<ExportEntry>& exports() const { return exports_; }
    std::uint64_t file_size() const { return file_size_; }
    std::string name_of_package() const { return package_name_; }

    // Reads an export's serialised data.
    bool read_export_data(const ExportEntry& e, std::vector<std::uint8_t>& out) const;
    // Finds an export by object name and class name (case-insensitive); returns its ref.
    ObjectRef find_export(std::string_view name, std::string_view class_name) const;

    const std::string& name(std::int32_t index) const;
    // Dotted path of an object, e.g. "Engine.Actor" or "HP3_Floors.Stone.Floor01".
    std::string object_path(ObjectRef ref) const;
    std::string object_name(ObjectRef ref) const;
    // Class name of an export ("Class" when class_ref is 0).
    std::string export_class(const ExportEntry& e) const;

    // Checks that every reference and every export's data range is valid.
    // Returns problems found (empty when the package is consistent).
    std::vector<std::string> validate() const;

private:
    PackageHeader header_;
    std::vector<NameEntry> names_;
    std::vector<ImportEntry> imports_;
    std::vector<ExportEntry> exports_;
    std::uint64_t file_size_ = 0;
    std::string package_name_;
    std::shared_ptr<ByteSource> source_;
};

}  // namespace lapifors::unreal
