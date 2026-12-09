#pragma once

// What the launcher knows about the imported game and the player's choices,
// kept apart from drawing so it is easy to test: settings, the import
// manifest, checking the files against it, saves, logs and the command line
// that starts the game.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace lapifors::launcher {

namespace fs = std::filesystem;

// Saved in <user data>/launcher.ini.
struct Settings {
    std::string display = "game";   // game (the in-game option), window or fullscreen
    std::string resolution;         // "" = the game's own, else "WxH"
    bool debug_console = false;
    bool skip_cutscenes = false;
    bool show_collision = false;
    bool dev_tools = false;         // F1 opens the dev tools menu in the game
    std::string start_map;          // "" = the intro
    bool minimize_on_play = true;
    std::string last_game = "hp3";
    std::string last_played;        // "YYYY-MM-DD HH:MM", local time
    std::string last_source;        // what the game was last imported from
};

Settings load_settings();
bool save_settings(const Settings& s);

fs::path game_dir();   // <user data>/hp3
fs::path logs_dir();   // <user data>/logs
fs::path saves_dir();  // <user data>/hp3/Save

// From the importer's manifest (lapifors-import.json).
struct ImportInfo {
    bool present = false;       // a usable import (System folder present)
    bool has_manifest = false;
    std::string source_kind, edition, language, volume_id;
    std::size_t files = 0;
    std::uint64_t bytes = 0;
    std::string imported_on;    // local date and time of the manifest
};
ImportInfo read_import_info();

struct ManifestFile {
    std::string path;
    std::uint64_t size = 0;
    std::uint32_t crc32 = 0;
};
std::vector<ManifestFile> read_manifest(const fs::path& manifest);

// Checks every imported file's size and CRC against the manifest.
struct VerifyResult {
    bool ok = false;
    std::size_t checked = 0, missing = 0, damaged = 0;
    std::vector<std::string> problems;  // the first few, as "path: what"
    std::string summary;
};
using Progress = std::function<void(std::uint64_t done, std::uint64_t total)>;
VerifyResult verify_game(const Progress& progress, const std::atomic<bool>& cancel);

// Removes the imported game data, keeping saved games and settings.
bool remove_game_data(std::string& error);

std::vector<std::string> list_maps();  // map file names, sorted
struct SaveInfo {
    std::string name, when;
};
std::vector<SaveInfo> list_saves();

// `lapifors run` arguments (after "run") for these settings.
std::vector<std::string> run_arguments(const Settings& s);

// A new log file for a game run; keeps the most recent 20.
fs::path new_log_file();
fs::path latest_log_file();

std::string format_bytes(std::uint64_t bytes);
std::string format_time(fs::file_time_type t);
std::string now_text();

// A file:// URL for a local path (for SDL_OpenURL).
std::string file_url(const fs::path& p);

}  // namespace lapifors::launcher
