#include "launcher/game_data.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

#include <miniz.h>

#include "platform/paths.h"
#include "platform/text.h"

namespace lapifors::launcher {

namespace {

fs::path settings_file() { return user_data_dir() / "launcher.ini"; }

bool parse_bool(const std::string& v) { return v == "1" || iequals(v, "true") || iequals(v, "yes"); }

std::tm local_tm(std::time_t t) {
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

std::string format_tm(const std::tm& tm, const char* fmt) {
    char buf[64];
    std::strftime(buf, sizeof buf, fmt, &tm);
    return buf;
}

// The string value after `"key":` on a line of the manifest.
bool json_string(std::string_view line, std::string_view key, std::string& out) {
    const std::string k = "\"" + std::string(key) + "\":";
    std::size_t p = line.find(k);
    if (p == std::string_view::npos) return false;
    p = line.find('"', p + k.size());
    if (p == std::string_view::npos) return false;
    out.clear();
    for (std::size_t i = p + 1; i < line.size(); ++i) {
        char c = line[i];
        if (c == '"') return true;
        if (c == '\\' && i + 1 < line.size()) {
            c = line[++i];
            if (c == 'u' && i + 4 < line.size()) {
                const unsigned v = static_cast<unsigned>(std::strtoul(std::string(line.substr(i + 1, 4)).c_str(), nullptr, 16));
                append_utf8(out, static_cast<char32_t>(v));
                i += 4;
                continue;
            }
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
        }
        out += c;
    }
    return false;
}

bool json_number(std::string_view line, std::string_view key, std::uint64_t& out) {
    const std::string k = "\"" + std::string(key) + "\":";
    std::size_t p = line.find(k);
    if (p == std::string_view::npos) return false;
    p += k.size();
    while (p < line.size() && line[p] == ' ') ++p;
    out = std::strtoull(std::string(line.substr(p, 24)).c_str(), nullptr, 10);
    return true;
}

}  // namespace

fs::path game_dir() { return user_data_dir() / "hp3"; }
fs::path logs_dir() { return user_data_dir() / "logs"; }
fs::path saves_dir() { return game_dir() / "Save"; }

Settings load_settings() {
    Settings s;
    std::ifstream in(settings_file());
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#' || line[0] == ';') continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "display") s.display = v;
        else if (k == "resolution") s.resolution = v;
        else if (k == "debug_console") s.debug_console = parse_bool(v);
        else if (k == "skip_cutscenes") s.skip_cutscenes = parse_bool(v);
        else if (k == "show_collision") s.show_collision = parse_bool(v);
        else if (k == "dev_tools") s.dev_tools = parse_bool(v);
        else if (k == "start_map") s.start_map = v;
        else if (k == "minimize_on_play") s.minimize_on_play = parse_bool(v);
        else if (k == "last_game") s.last_game = v;
        else if (k == "last_played") s.last_played = v;
        else if (k == "last_source") s.last_source = v;
    }
    if (s.display != "window" && s.display != "fullscreen") s.display = "game";
    return s;
}

bool save_settings(const Settings& s) {
    std::error_code ec;
    fs::create_directories(user_data_dir(), ec);
    std::ofstream out(settings_file(), std::ios::trunc);
    if (!out) return false;
    out << "# Lapifors launcher settings\n";
    out << "display=" << s.display << "\n";
    out << "resolution=" << s.resolution << "\n";
    out << "debug_console=" << (s.debug_console ? 1 : 0) << "\n";
    out << "skip_cutscenes=" << (s.skip_cutscenes ? 1 : 0) << "\n";
    out << "show_collision=" << (s.show_collision ? 1 : 0) << "\n";
    out << "dev_tools=" << (s.dev_tools ? 1 : 0) << "\n";
    out << "start_map=" << s.start_map << "\n";
    out << "minimize_on_play=" << (s.minimize_on_play ? 1 : 0) << "\n";
    out << "last_game=" << s.last_game << "\n";
    out << "last_played=" << s.last_played << "\n";
    out << "last_source=" << s.last_source << "\n";
    return static_cast<bool>(out);
}

ImportInfo read_import_info() {
    ImportInfo info;
    info.present = !imported_system_dir().empty();
    const fs::path manifest = game_dir() / "lapifors-import.json";
    std::ifstream in(manifest);
    if (!in) return info;
    info.has_manifest = true;
    std::string line, v;
    bool in_files = false;
    while (std::getline(in, line)) {
        if (line.find("\"files\":") != std::string::npos) {
            in_files = true;
            continue;
        }
        if (in_files) {
            std::uint64_t size = 0;
            if (json_number(line, "size", size)) {
                ++info.files;
                info.bytes += size;
            }
            continue;
        }
        if (json_string(line, "source_kind", v)) info.source_kind = v;
        else if (json_string(line, "edition", v)) info.edition = v;
        else if (json_string(line, "language", v)) info.language = v;
        else if (json_string(line, "volume_id", v)) info.volume_id = v;
    }
    std::error_code ec;
    const auto t = fs::last_write_time(manifest, ec);
    if (!ec) info.imported_on = format_time(t);
    return info;
}

std::vector<ManifestFile> read_manifest(const fs::path& manifest) {
    std::vector<ManifestFile> files;
    std::ifstream in(manifest);
    std::string line;
    while (std::getline(in, line)) {
        ManifestFile f;
        std::string crc;
        if (!json_string(line, "path", f.path) || !json_number(line, "size", f.size)) continue;
        if (json_string(line, "crc32", crc)) f.crc32 = static_cast<std::uint32_t>(std::strtoul(crc.c_str(), nullptr, 16));
        files.push_back(std::move(f));
    }
    return files;
}

VerifyResult verify_game(const Progress& progress, const std::atomic<bool>& cancel) {
    VerifyResult r;
    const fs::path root = game_dir();
    const auto files = read_manifest(root / "lapifors-import.json");
    if (files.empty()) {
        r.summary = imported_system_dir().empty()
                        ? "No game data is imported yet."
                        : "This copy was imported without a file list, so it cannot be checked. Import it again to add one.";
        return r;
    }
    std::uint64_t total = 0, done = 0;
    for (const auto& f : files) total += f.size;
    std::vector<unsigned char> buf(1 << 20);
    auto problem = [&](const std::string& s) {
        if (r.problems.size() < 12) r.problems.push_back(s);
    };
    for (const auto& f : files) {
        if (cancel) {
            r.summary = "Check stopped.";
            return r;
        }
        ++r.checked;
        const fs::path p = root / path_from_utf8(f.path);
        std::error_code ec;
        const auto size = fs::file_size(p, ec);
        if (ec) {
            ++r.missing;
            problem(f.path + ": missing");
            done += f.size;
            continue;
        }
        if (size != f.size) {
            ++r.damaged;
            problem(f.path + ": wrong size");
            done += f.size;
            continue;
        }
        std::ifstream in(p, std::ios::binary);
        mz_ulong crc = MZ_CRC32_INIT;
        while (in) {
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            const auto n = static_cast<std::size_t>(in.gcount());
            if (!n) break;
            crc = mz_crc32(crc, buf.data(), n);
            done += n;
            if (progress) progress(done, total);
            if (cancel) break;
        }
        if (static_cast<std::uint32_t>(crc) != f.crc32) {
            ++r.damaged;
            problem(f.path + ": contents changed");
        }
    }
    r.ok = r.missing == 0 && r.damaged == 0;
    if (r.ok) {
        r.summary = "All " + std::to_string(r.checked) + " files are as imported.";
    } else {
        r.summary = std::to_string(r.missing + r.damaged) + " of " + std::to_string(r.checked) +
                    " files are missing or changed. Import the game again to repair them.";
    }
    return r;
}

bool remove_game_data(std::string& error) {
    const fs::path root = game_dir();
    std::error_code ec;
    if (!fs::exists(root / "lapifors-import.json", ec) && imported_system_dir().empty()) {
        error = "There is no imported game to remove.";
        return false;
    }
    for (const auto& e : fs::directory_iterator(root, ec)) {
        const std::string name = path_to_utf8(e.path().filename());
        if (name == "Save" || name == "LapiforsUser.ini" || name == "LapiforsSystem.ini") continue;
        std::error_code rm;
        fs::remove_all(e.path(), rm);
        if (rm) {
            error = "Could not remove " + path_to_utf8(e.path()) + ": " + rm.message();
            return false;
        }
    }
    return true;
}

std::vector<std::string> list_maps() {
    std::vector<std::string> maps;
    std::error_code ec;
    for (const char* name : {"maps", "Maps"}) {
        const fs::path dir = game_dir() / name;
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (ends_with_icase(path_to_utf8(e.path().filename()), ".unr")) maps.push_back(path_to_utf8(e.path().filename()));
        }
        break;
    }
    std::sort(maps.begin(), maps.end(), [](const std::string& a, const std::string& b) { return to_lower(a) < to_lower(b); });
    return maps;
}

std::vector<SaveInfo> list_saves() {
    std::vector<std::pair<fs::file_time_type, SaveInfo>> found;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(saves_dir(), ec)) {
        const std::string name = path_to_utf8(e.path().filename());
        if (!ends_with_icase(name, ".usa")) continue;
        const auto t = fs::last_write_time(e.path(), ec);
        found.push_back({t, {name.substr(0, name.size() - 4), format_time(t)}});
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<SaveInfo> out;
    for (auto& f : found) out.push_back(std::move(f.second));
    return out;
}

std::vector<std::string> run_arguments(const Settings& s) {
    std::vector<std::string> a{"run"};
    if (s.display == "window") a.push_back("--windowed");
    else if (s.display == "fullscreen") a.push_back("--fullscreen");
    if (!s.resolution.empty()) {
        a.push_back("--size");
        a.push_back(s.resolution);
    }
    if (!s.start_map.empty()) {
        a.push_back("--map");
        a.push_back(s.start_map);
    }
    if (s.debug_console) a.push_back("--debug-console");
    if (s.skip_cutscenes) a.push_back("--skip-cutscenes");
    if (s.show_collision) a.push_back("--show-collision");
    if (s.dev_tools) a.push_back("--dev-tools");
    return a;
}

fs::path new_log_file() {
    std::error_code ec;
    fs::create_directories(logs_dir(), ec);
    // Keep the most recent 20.
    std::vector<fs::path> logs;
    for (const auto& e : fs::directory_iterator(logs_dir(), ec))
        if (e.path().extension() == ".log") logs.push_back(e.path());
    std::sort(logs.begin(), logs.end());
    while (logs.size() >= 20) {
        fs::remove(logs.front(), ec);
        logs.erase(logs.begin());
    }
    const std::tm tm = local_tm(std::time(nullptr));
    return logs_dir() / ("game-" + format_tm(tm, "%Y%m%d-%H%M%S") + ".log");
}

fs::path latest_log_file() {
    std::error_code ec;
    fs::path best;
    for (const auto& e : fs::directory_iterator(logs_dir(), ec))
        if (e.path().extension() == ".log" && e.path() > best) best = e.path();
    return best;
}

std::string format_bytes(std::uint64_t bytes) {
    char buf[32];
    if (bytes >= (1ull << 30)) std::snprintf(buf, sizeof buf, "%.1f GB", static_cast<double>(bytes) / (1ull << 30));
    else if (bytes >= (1ull << 20)) std::snprintf(buf, sizeof buf, "%.0f MB", static_cast<double>(bytes) / (1ull << 20));
    else std::snprintf(buf, sizeof buf, "%llu KB", static_cast<unsigned long long>(bytes / 1024));
    return buf;
}

std::string format_time(fs::file_time_type t) {
    using namespace std::chrono;
    const auto sys = time_point_cast<system_clock::duration>(t - fs::file_time_type::clock::now() + system_clock::now());
    return format_tm(local_tm(system_clock::to_time_t(sys)), "%d %b %Y, %H:%M");
}

std::string now_text() { return format_tm(local_tm(std::time(nullptr)), "%d %b %Y, %H:%M"); }

std::string file_url(const fs::path& p) {
    std::string s = path_to_utf8(fs::absolute(p));
#ifdef _WIN32
    std::replace(s.begin(), s.end(), '\\', '/');
    s = "/" + s;
#endif
    std::string out = "file://";
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':') {
            out += static_cast<char>(c);
        } else {
            char buf[4];
            std::snprintf(buf, sizeof buf, "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

}  // namespace lapifors::launcher
