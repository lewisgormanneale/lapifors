#include "import/importer.h"

#include <array>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>

#include <miniz.h>

#include "import/byte_source.h"
#include "import/disc_image.h"
#include "import/iso9660.h"
#include "import/zip_reader.h"
#include "platform/paths.h"
#include "platform/text.h"

namespace fs = std::filesystem;

namespace lapifors {

namespace {

constexpr std::array<std::string_view, 9> kGameDirs = {
    "animations", "help", "maps", "movies", "music", "sounds", "staticmeshes", "system", "textures",
};

constexpr std::array<std::string_view, 4> kRequiredFiles = {
    "system/Core.u", "system/Engine.u", "system/HGame.u", "maps/Entry.unr",
};

struct LanguagePack {
    std::string_view code;
    std::string_view archive;
};
constexpr std::array<LanguagePack, 3> kEuLanguages = {{
    {"en", "en-uk_compressed.zip"},
    {"nl", "nl_compressed.zip"},
    {"sv", "sv_compressed.zip"},
}};

// A game disc's files, from an image or from a folder.
class DiscFiles {
public:
    virtual ~DiscFiles() = default;
    virtual std::unique_ptr<ByteSource> open(std::string_view path) = 0;
    virtual std::string volume_id() const { return {}; }
};

class ImageDiscFiles final : public DiscFiles {
public:
    ImageDiscFiles(std::unique_ptr<DiscImage> disc, IsoFilesystem fs)
        : disc_(std::move(disc)), fs_(std::move(fs)) {}
    std::unique_ptr<ByteSource> open(std::string_view path) override {
        auto e = fs_.find(path);
        if (!e || e->is_dir) return nullptr;
        return fs_.open(*e);
    }
    std::string volume_id() const override { return fs_.volume_id(); }

private:
    std::unique_ptr<DiscImage> disc_;
    IsoFilesystem fs_;
};

std::optional<fs::path> find_icase(const fs::path& dir, std::string_view relative) {
    fs::path current = dir;
    std::string_view rest = relative;
    while (!rest.empty()) {
        auto slash = rest.find('/');
        std::string_view part = rest.substr(0, slash);
        rest = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
        std::error_code ec;
        bool found = false;
        for (const auto& entry : fs::directory_iterator(current, ec)) {
            if (iequals(path_to_utf8(entry.path().filename()), part)) {
                current = entry.path();
                found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }
    return current;
}

class FolderDiscFiles final : public DiscFiles {
public:
    explicit FolderDiscFiles(fs::path root) : root_(std::move(root)) {}
    std::unique_ptr<ByteSource> open(std::string_view path) override {
        auto p = find_icase(root_, path);
        if (!p || !fs::is_regular_file(*p)) return nullptr;
        return FileByteSource::open(*p);
    }

private:
    fs::path root_;
};

// Collects output files in a staging folder and records the manifest.
class Writer {
public:
    explicit Writer(fs::path staging) : staging_(std::move(staging)) {}

    // Returns where `canonical` should be written, reusing an earlier spelling
    // that differs only in case so later sources override earlier ones.
    fs::path target(const std::string& canonical, const std::string& origin) {
        std::string key = to_lower(canonical);
        auto [it, inserted] = spelling_.try_emplace(key, canonical);
        origin_[it->second] = origin;
        return staging_ / path_from_utf8(it->second);
    }

    bool write_manifest(const ImportReport& report, const ImportOptions& opts, std::string& error) {
        std::ofstream out(staging_ / "lapifors-import.json", std::ios::trunc);
        if (!out) {
            error = "cannot write manifest";
            return false;
        }
        out << "{\n";
        out << "  \"format\": 1,\n";
        out << "  \"game\": \"hp3\",\n";
        out << "  \"source_kind\": " << quote(report.source_kind) << ",\n";
        out << "  \"edition\": " << quote(report.edition) << ",\n";
        out << "  \"language\": " << quote(opts.language) << ",\n";
        out << "  \"volume_id\": " << quote(report.volume_id) << ",\n";
        out << "  \"files\": [\n";
        bool first = true;
        for (const auto& [key, spelling] : spelling_) {
            fs::path p = staging_ / path_from_utf8(spelling);
            std::error_code ec;
            auto size = fs::file_size(p, ec);
            if (ec) continue;
            if (!first) out << ",\n";
            first = false;
            out << "    {\"path\": " << quote(spelling) << ", \"size\": " << size
                << ", \"crc32\": \"" << hex32(crc_of(p)) << "\", \"from\": "
                << quote(origin_[spelling]) << "}";
        }
        out << "\n  ]\n}\n";
        return static_cast<bool>(out);
    }

    std::size_t file_count() const { return spelling_.size(); }

private:
    static std::string quote(std::string_view s) {
        std::string out = "\"";
        for (char c : s) {
            if (c == '"' || c == '\\') {
                out += '\\';
                out += c;
            } else if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += c;
            }
        }
        return out + "\"";
    }
    static std::string hex32(std::uint32_t v) {
        char buf[9];
        std::snprintf(buf, sizeof buf, "%08x", v);
        return buf;
    }
    static std::uint32_t crc_of(const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        std::vector<char> buf(256 * 1024);
        mz_ulong crc = MZ_CRC32_INIT;
        while (in) {
            in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            auto n = static_cast<std::size_t>(in.gcount());
            if (n == 0) break;
            crc = mz_crc32(crc, reinterpret_cast<const unsigned char*>(buf.data()), n);
        }
        return static_cast<std::uint32_t>(crc);
    }

    fs::path staging_;
    std::map<std::string, std::string> spelling_;  // lower-case path -> spelling written
    std::map<std::string, std::string> origin_;
};

bool extract_archive(DiscFiles& disc, std::string_view archive_name, Writer& writer,
                     ImportReport& report, const ImportLog& log, std::string& error) {
    auto source = disc.open(archive_name);
    if (!source) {
        error = std::string(archive_name) + " not found on the disc";
        return false;
    }
    auto zip = ZipReader::open(*source, error);
    if (!zip) {
        error = std::string(archive_name) + ": " + error;
        return false;
    }
    std::uint64_t total = 0;
    for (const auto& e : zip->entries()) total += e.size;
    log(std::string(archive_name) + ": " + std::to_string(zip->entries().size()) + " entries, " +
        std::to_string(total / (1024 * 1024)) + " MB");

    std::uint64_t done = 0;
    int last_pct = 0;
    for (const auto& entry : zip->entries()) {
        if (entry.is_dir()) continue;
        auto canonical = canonical_game_path(entry.name);
        if (!canonical) {
            report.warnings.push_back("skipped unexpected path in " + std::string(archive_name) +
                                      ": " + entry.name);
            ++report.skipped;
            continue;
        }
        if (is_skipped_game_file(*canonical)) {
            ++report.skipped;
            continue;
        }
        fs::path dest = writer.target(*canonical, std::string(archive_name));
        if (!zip->extract(entry, dest, error)) {
            error = std::string(archive_name) + ": " + entry.name + ": " + error;
            return false;
        }
        report.bytes += entry.size;
        done += entry.size;
        int pct = total ? static_cast<int>(done * 100 / total) : 100;
        if (pct / 10 > last_pct / 10) {
            log("  " + std::to_string(pct) + "%");
            last_pct = pct;
        }
    }
    return true;
}

bool copy_source(ByteSource& src, const fs::path& dest, std::string& error) {
    std::error_code ec;
    fs::create_directories(dest.parent_path(), ec);
    std::ofstream out(dest, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot create " + path_to_utf8(dest);
        return false;
    }
    std::vector<std::uint8_t> buf(256 * 1024);
    std::uint64_t pos = 0;
    while (pos < src.size()) {
        std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(), src.size() - pos));
        if (!src.read(pos, std::span(buf.data(), n))) {
            error = "read error";
            return false;
        }
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(n));
        pos += n;
    }
    out.close();
    if (!out) {
        error = "write error";
        return false;
    }
    return true;
}

bool import_disc(DiscFiles& disc, const ImportOptions& opts, Writer* writer, ImportReport& report,
                 const ImportLog& log, std::string& error) {
    if (!disc.open("compressed.zip")) {
        error = "this does not look like a Prisoner of Azkaban PC disc (no compressed.zip)";
        return false;
    }
    report.volume_id = disc.volume_id();

    bool eu = false;
    for (const auto& lp : kEuLanguages) {
        if (disc.open(lp.archive)) {
            eu = true;
            report.languages_available.emplace_back(lp.code);
        }
    }
    report.edition = eu ? "EU" : "US";
    if (!eu) report.languages_available = {"en"};

    const LanguagePack* pack = nullptr;
    if (eu) {
        for (const auto& lp : kEuLanguages) {
            if (lp.code == opts.language && disc.open(lp.archive)) pack = &lp;
        }
    }
    bool language_ok = eu ? pack != nullptr : opts.language == "en";
    if (!language_ok) {
        std::string avail;
        for (const auto& l : report.languages_available) avail += (avail.empty() ? "" : ", ") + l;
        error = "language '" + opts.language + "' is not on this disc (available: " + avail + ")";
        return false;
    }
    if (!writer) return true;  // list only

    if (!extract_archive(disc, "compressed.zip", *writer, report, log, error)) return false;
    if (pack) {
        if (!extract_archive(disc, pack->archive, *writer, report, log, error)) return false;
        if (pack->code != "en") {
            report.warnings.push_back(
                "the " + std::string(pack->code) +
                " language pack is imported as stored on the disc; Lapifors has only been "
                "checked with English so far");
        }
    }

    // The installer copies this package from the disc's System folder, replacing the
    // copy inside compressed.zip.
    if (auto pkg = disc.open("System/kwGame.u")) {
        fs::path dest = writer->target("system/kwGame.u", "System/kwGame.u");
        if (!copy_source(*pkg, dest, error)) return false;
        log("System/kwGame.u: copied from the disc");
    }
    return true;
}

std::optional<fs::path> find_install_root(const fs::path& source) {
    for (const fs::path& candidate : {source, source / "Game Files"}) {
        auto core = find_icase(candidate, "system/Core.u");
        if (core && fs::is_regular_file(*core)) return candidate;
    }
    return std::nullopt;
}

bool import_installed(const fs::path& root, Writer* writer, ImportReport& report,
                      const ImportLog& log, std::string& error) {
    report.edition = "unknown";
    report.languages_available = {"en"};
    if (!writer) return true;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file()) continue;
        std::string rel = path_to_utf8(fs::relative(it->path(), root));
        auto canonical = canonical_game_path(rel);
        if (!canonical || is_skipped_game_file(*canonical)) {
            ++report.skipped;
            continue;
        }
        auto src = FileByteSource::open(it->path());
        if (!src) {
            error = "cannot read " + rel;
            return false;
        }
        fs::path dest = writer->target(*canonical, "installed copy");
        if (!copy_source(*src, dest, error)) return false;
        report.bytes += src->size();
    }
    if (ec) {
        error = "cannot walk " + path_to_utf8(root) + ": " + ec.message();
        return false;
    }
    log("copied " + std::to_string(writer->file_count()) + " files from the installed copy");
    return true;
}

}  // namespace

std::optional<std::string> canonical_game_path(std::string_view stored) {
    std::string s(stored);
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    if (s.empty() || s.front() == '/' || s.find(':') != std::string::npos) return std::nullopt;
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= s.size()) {
        auto slash = s.find('/', start);
        std::string part = s.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..") return std::nullopt;
        if (!part.empty() && part != ".") parts.push_back(std::move(part));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (parts.size() < 2) return std::nullopt;
    std::string top = to_lower(parts[0]);
    bool known = false;
    for (auto d : kGameDirs) known = known || top == d;
    if (!known) return std::nullopt;
    std::string out = top;
    for (std::size_t i = 1; i < parts.size(); ++i) out += "/" + parts[i];
    return out;
}

bool is_skipped_game_file(std::string_view path) {
    for (auto ext : {".exe", ".dll", ".so", ".016", ".256"}) {
        if (ends_with_icase(path, ext)) return true;
    }
    return to_lower(path).find(".so.") != std::string::npos;
}

std::optional<ImportReport> import_game(const ImportOptions& opts, const ImportLog& log,
                                        std::string& error) {
    ImportReport report;
    std::error_code ec;
    if (!fs::exists(opts.source, ec)) {
        error = "source not found: " + path_to_utf8(opts.source);
        return std::nullopt;
    }

    std::unique_ptr<DiscFiles> disc;
    std::optional<fs::path> install_root;
    if (fs::is_directory(opts.source, ec)) {
        if (find_icase(opts.source, "compressed.zip")) {
            report.source_kind = "disc folder";
            disc = std::make_unique<FolderDiscFiles>(opts.source);
        } else if ((install_root = find_install_root(opts.source))) {
            report.source_kind = "installed copy";
        } else {
            error = "folder is neither a disc copy (no compressed.zip) nor an installed game "
                    "(no system/Core.u)";
            return std::nullopt;
        }
    } else {
        auto image = DiscImage::open(opts.source, error);
        if (!image) return std::nullopt;
        auto iso = IsoFilesystem::mount(*image, error);
        if (!iso) return std::nullopt;
        report.source_kind = "disc image";
        disc = std::make_unique<ImageDiscFiles>(std::move(image), std::move(*iso));
    }

    if (opts.list_only) {
        bool ok = disc ? import_disc(*disc, opts, nullptr, report, log, error)
                       : import_installed(*install_root, nullptr, report, log, error);
        return ok ? std::optional(report) : std::nullopt;
    }

    if (is_inside_lapifors_repo(opts.dest)) {
        error = "refusing to import into the Lapifors source folder; game data must stay outside "
                "the repository";
        return std::nullopt;
    }
    // A folder holding only the player's saves and settings (left behind when
    // the game data was removed) takes a new import as it is.
    auto only_player_files = [&] {
        for (const auto& e : fs::directory_iterator(opts.dest, ec)) {
            const std::string name = path_to_utf8(e.path().filename());
            if (name != "Save" && name != "LapiforsUser.ini" && name != "LapiforsSystem.ini") return false;
        }
        return true;
    };
    if (fs::exists(opts.dest, ec) && !fs::is_empty(opts.dest, ec) && !only_player_files()) {
        // Only ever replace a folder that holds a previous Lapifors import.
        if (!fs::exists(opts.dest / "lapifors-import.json", ec)) {
            error = path_to_utf8(opts.dest) +
                    " is not empty and is not a Lapifors import; choose another --dest";
            return std::nullopt;
        }
        if (!opts.force) {
            error = "game data is already imported at " + path_to_utf8(opts.dest) +
                    "; use --force to replace it";
            return std::nullopt;
        }
    }

    fs::path staging = opts.dest;
    staging += ".importing";
    fs::remove_all(staging, ec);
    fs::create_directories(staging, ec);
    if (ec) {
        error = "cannot create " + path_to_utf8(staging) + ": " + ec.message();
        return std::nullopt;
    }
    auto cleanup = [&] { fs::remove_all(staging, ec); };

    Writer writer(staging);
    bool ok = disc ? import_disc(*disc, opts, &writer, report, log, error)
                   : import_installed(*install_root, &writer, report, log, error);
    if (!ok) {
        cleanup();
        return std::nullopt;
    }

    for (auto required : kRequiredFiles) {
        if (!find_icase(staging, required)) {
            error = "import is missing " + std::string(required) + "; the source may be incomplete";
            cleanup();
            return std::nullopt;
        }
    }

    report.files = writer.file_count();
    if (!writer.write_manifest(report, opts, error)) {
        cleanup();
        return std::nullopt;
    }

    // The player's saved games and settings live beside the game data: keep
    // them when an import replaces an earlier one.
    for (const char* keep : {"Save", "LapiforsUser.ini", "LapiforsSystem.ini"}) {
        const fs::path from = opts.dest / keep;
        if (fs::exists(from, ec)) fs::rename(from, staging / keep, ec);
        ec.clear();
    }
    fs::remove_all(opts.dest, ec);
    fs::create_directories(opts.dest.parent_path(), ec);
    fs::rename(staging, opts.dest, ec);
    if (ec) {
        error = "cannot move import into place: " + ec.message();
        cleanup();
        return std::nullopt;
    }
    return report;
}

}  // namespace lapifors
