#pragma once

// Imports Prisoner of Azkaban game data from a disc image, a folder holding
// the disc's contents, or an installed copy, into a clean data folder.
//
// Only data files are imported. Executables, DLLs and copy-protection files
// are skipped: Lapifors never runs them.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lapifors {

struct ImportOptions {
    std::filesystem::path source;
    std::filesystem::path dest;      // the game data folder to create
    std::string language = "en";     // en, nl or sv (nl/sv need the EU disc)
    bool force = false;              // replace an existing import (saved games and settings are kept)
    bool list_only = false;          // describe the source, extract nothing
};

struct ImportReport {
    std::string source_kind;         // "disc image", "disc folder" or "installed copy"
    std::string edition;             // "US", "EU" or "unknown"
    std::string volume_id;
    std::vector<std::string> languages_available;
    std::size_t files = 0;
    std::uint64_t bytes = 0;
    std::size_t skipped = 0;
    std::vector<std::string> warnings;
};

using ImportLog = std::function<void(std::string_view)>;

// Returns nullopt and sets error on failure; nothing is left in `dest` then.
std::optional<ImportReport> import_game(const ImportOptions& options, const ImportLog& log,
                                        std::string& error);

// Maps a path stored on the disc ("system\\Core.u") to its place in the data
// folder ("system/Core.u"). Returns nullopt for paths outside the game's
// folders and for anything unsafe ("..", absolute paths).
std::optional<std::string> canonical_game_path(std::string_view stored);

// True for files the importer deliberately leaves out (executables, DLLs, DRM files).
bool is_skipped_game_file(std::string_view canonical_path);

}  // namespace lapifors
