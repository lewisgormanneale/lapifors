#include "platform/paths.h"

#include <cstdlib>

namespace lapifors {

std::filesystem::path path_from_utf8(std::string_view utf8) {
    std::u8string s(utf8.begin(), utf8.end());
    return std::filesystem::path(s);
}

std::string path_to_utf8(const std::filesystem::path& path) {
    auto s = path.u8string();
    return std::string(s.begin(), s.end());
}

namespace {

std::filesystem::path env_path(const char* name) {
#ifdef _WIN32
    std::wstring wname(name, name + std::char_traits<char>::length(name));
    if (const wchar_t* v = _wgetenv(wname.c_str()); v && *v) return std::filesystem::path(v);
#else
    if (const char* v = std::getenv(name); v && *v) return path_from_utf8(v);
#endif
    return {};
}

}  // namespace

std::filesystem::path user_data_dir() {
    if (auto p = env_path("LAPIFORS_DATA_DIR"); !p.empty()) return p;
#if defined(_WIN32)
    if (auto p = env_path("APPDATA"); !p.empty()) return p / "Lapifors";
#elif defined(__APPLE__)
    if (auto p = env_path("HOME"); !p.empty()) return p / "Library" / "Application Support" / "Lapifors";
#else
    if (auto p = env_path("XDG_DATA_HOME"); !p.empty()) return p / "lapifors";
    if (auto p = env_path("HOME"); !p.empty()) return p / ".local" / "share" / "lapifors";
#endif
    return std::filesystem::current_path() / "lapifors-data";
}

std::filesystem::path imported_system_dir() {
    std::error_code ec;
    for (const char* name : {"system", "System"}) {
        auto p = user_data_dir() / "hp3" / name;
        if (std::filesystem::is_directory(p, ec)) return p;
    }
    return {};
}

bool is_inside_lapifors_repo(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::absolute(path, ec), ec);
    for (; !p.empty(); p = p.parent_path()) {
        if (fs::exists(p / ".git", ec) && fs::exists(p / "tools" / "check_no_game_files.py", ec)) {
            return true;
        }
        if (p == p.parent_path()) break;
    }
    return false;
}

}  // namespace lapifors
