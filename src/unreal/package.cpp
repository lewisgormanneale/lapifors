#include "unreal/package.h"

#include "unreal/archive.h"

#include "platform/paths.h"
#include "platform/text.h"

namespace lapifors::unreal {

namespace {
const std::string kNone = "None";
constexpr std::uint32_t kMaxTableEntries = 1u << 22;
}  // namespace

std::optional<Package> Package::open(const std::filesystem::path& path, std::string& error) {
    std::shared_ptr<ByteSource> source = FileByteSource::open(path);
    if (!source) {
        error = "cannot open file";
        return std::nullopt;
    }
    auto pkg = read(std::move(source), error);
    if (pkg) pkg->package_name_ = path_to_utf8(path.stem());
    return pkg;
}

std::optional<Package> Package::read(std::shared_ptr<ByteSource> source, std::string& error) {
    Package pkg;
    pkg.source_ = source;
    pkg.file_size_ = source->size();
    Archive ar(*source);
    auto& h = pkg.header_;

    if (ar.u32() != kPackageTag || !ar.ok()) {
        error = "not an Unreal package (bad signature)";
        return std::nullopt;
    }
    h.file_version = ar.u16();
    h.licensee_version = ar.u16();
    h.package_flags = ar.u32();
    h.name_count = ar.u32();
    h.name_offset = ar.u32();
    h.export_count = ar.u32();
    h.export_offset = ar.u32();
    h.import_count = ar.u32();
    h.import_offset = ar.u32();
    if (h.file_version < 61) {
        error = "package version " + std::to_string(h.file_version) + " is not supported";
        return std::nullopt;
    }
    if (h.file_version >= 68) {
        ar.bytes(h.guid, sizeof h.guid);
        std::uint32_t generations = ar.u32();
        if (generations > 4096) {
            error = "corrupt header (generation count)";
            return std::nullopt;
        }
        for (std::uint32_t i = 0; i < generations && ar.ok(); ++i) {
            Generation g;
            g.export_count = ar.u32();
            g.name_count = ar.u32();
            h.generations.push_back(g);
        }
    }
    if (!ar.ok() || h.name_count > kMaxTableEntries || h.import_count > kMaxTableEntries ||
        h.export_count > kMaxTableEntries) {
        error = "corrupt header";
        return std::nullopt;
    }

    ar.seek(h.name_offset);
    pkg.names_.reserve(h.name_count);
    for (std::uint32_t i = 0; i < h.name_count && ar.ok(); ++i) {
        NameEntry n;
        n.text = h.file_version >= 64 ? ar.fstring() : ar.zstring();
        n.flags = ar.u32();
        pkg.names_.push_back(std::move(n));
    }

    ar.seek(h.import_offset);
    pkg.imports_.reserve(h.import_count);
    for (std::uint32_t i = 0; i < h.import_count && ar.ok(); ++i) {
        ImportEntry im;
        im.class_package = ar.compact_index();
        im.class_name = ar.compact_index();
        im.outer = ar.i32();
        im.object_name = ar.compact_index();
        pkg.imports_.push_back(im);
    }

    ar.seek(h.export_offset);
    pkg.exports_.reserve(h.export_count);
    for (std::uint32_t i = 0; i < h.export_count && ar.ok(); ++i) {
        ExportEntry ex;
        ex.class_ref = ar.compact_index();
        ex.super_ref = ar.compact_index();
        ex.outer = ar.i32();
        ex.object_name = ar.compact_index();
        ex.object_flags = ar.u32();
        ex.serial_size = ar.compact_index();
        if (ex.serial_size > 0) ex.serial_offset = ar.compact_index();
        pkg.exports_.push_back(ex);
    }

    if (!ar.ok()) {
        error = "truncated or corrupt package tables";
        return std::nullopt;
    }
    return pkg;
}

const std::string& Package::name(std::int32_t index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= names_.size()) return kNone;
    return names_[static_cast<std::size_t>(index)].text;
}

std::string Package::object_name(ObjectRef ref) const {
    if (ref > 0 && static_cast<std::size_t>(ref) <= exports_.size())
        return name(exports_[static_cast<std::size_t>(ref - 1)].object_name);
    if (ref < 0 && static_cast<std::size_t>(-ref) <= imports_.size())
        return name(imports_[static_cast<std::size_t>(-ref - 1)].object_name);
    return kNone;
}

std::string Package::object_path(ObjectRef ref) const {
    std::string path;
    for (int depth = 0; ref != 0 && depth < 64; ++depth) {
        std::string part = object_name(ref);
        path = path.empty() ? part : part + "." + path;
        if (ref > 0 && static_cast<std::size_t>(ref) <= exports_.size())
            ref = exports_[static_cast<std::size_t>(ref - 1)].outer;
        else if (ref < 0 && static_cast<std::size_t>(-ref) <= imports_.size())
            ref = imports_[static_cast<std::size_t>(-ref - 1)].outer;
        else
            break;
    }
    return path;
}

std::string Package::export_class(const ExportEntry& e) const {
    return e.class_ref == 0 ? "Class" : object_name(e.class_ref);
}

bool Package::read_export_data(const ExportEntry& e, std::vector<std::uint8_t>& out) const {
    if (e.serial_size < 0 || e.serial_offset < 0 ||
        std::uint64_t(e.serial_offset) + std::uint64_t(e.serial_size) > file_size_)
        return false;
    out.resize(static_cast<std::size_t>(e.serial_size));
    return source_->read(static_cast<std::uint64_t>(e.serial_offset), out);
}

ObjectRef Package::find_export(std::string_view object, std::string_view class_name) const {
    for (std::size_t i = 0; i < exports_.size(); ++i) {
        const auto& e = exports_[i];
        if (iequals(name(e.object_name), object) && iequals(export_class(e), class_name))
            return static_cast<ObjectRef>(i + 1);
    }
    return 0;
}

std::vector<std::string> Package::validate() const {
    std::vector<std::string> problems;
    auto ref_ok = [&](ObjectRef r) {
        return r == 0 || (r > 0 && static_cast<std::size_t>(r) <= exports_.size()) ||
               (r < 0 && static_cast<std::size_t>(-r) <= imports_.size());
    };
    auto name_ok = [&](std::int32_t n) {
        return n >= 0 && static_cast<std::size_t>(n) < names_.size();
    };
    for (std::size_t i = 0; i < imports_.size() && problems.size() < 20; ++i) {
        const auto& im = imports_[i];
        if (!name_ok(im.class_package) || !name_ok(im.class_name) || !name_ok(im.object_name) ||
            !ref_ok(im.outer))
            problems.push_back("import " + std::to_string(i) + " has a bad reference");
    }
    for (std::size_t i = 0; i < exports_.size() && problems.size() < 20; ++i) {
        const auto& ex = exports_[i];
        if (!name_ok(ex.object_name) || !ref_ok(ex.class_ref) || !ref_ok(ex.super_ref) ||
            !ref_ok(ex.outer))
            problems.push_back("export " + std::to_string(i) + " has a bad reference");
        if (ex.serial_size < 0 || ex.serial_offset < 0 ||
            std::uint64_t(ex.serial_offset) + std::uint64_t(ex.serial_size) > file_size_)
            problems.push_back("export " + std::to_string(i) + " (" + name(ex.object_name) +
                               ") data lies outside the file");
    }
    return problems;
}

}  // namespace lapifors::unreal
