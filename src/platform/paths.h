#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace lapifors {

// UTF-8 <-> filesystem path conversion that behaves the same on every platform.
std::filesystem::path path_from_utf8(std::string_view utf8);
std::string path_to_utf8(const std::filesystem::path& path);

// Per-user folder where Lapifors keeps imported game data.
//   $LAPIFORS_DATA_DIR if set, otherwise
//   macOS:   ~/Library/Application Support/Lapifors
//   Windows: %APPDATA%\Lapifors
//   Linux:   $XDG_DATA_HOME/lapifors or ~/.local/share/lapifors
std::filesystem::path user_data_dir();

// The imported game's System folder (user_data_dir()/hp3/system), or an empty
// path when no game has been imported there.
std::filesystem::path imported_system_dir();

// The running program's own file (empty if it cannot be found).
std::filesystem::path executable_path();

// True when `path` is inside a Lapifors source checkout. Game data and anything
// derived from it must never be written there.
bool is_inside_lapifors_repo(const std::filesystem::path& path);

}  // namespace lapifors
