#pragma once

// Unreal configuration and localization files (.ini, .int): sections of
// Key=Value lines, read case-insensitively. Files are Latin-1/UTF-8 or UTF-16LE
// with a byte order mark; values come back as UTF-8.

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lapifors::unreal {

class IniFile {
public:
    static std::optional<IniFile> load(const std::filesystem::path& path);
    static IniFile parse(std::string_view bytes);

    // The first value of a key ("Key=..." or "Key[0]=...").
    std::optional<std::string> get(std::string_view section, std::string_view key) const;
    // Every value of a key, for config arrays: repeated "Key=" lines, or
    // "Key[i]=" lines placed at their index.
    std::vector<std::string> get_all(std::string_view section, std::string_view key) const;
    bool has_section(std::string_view section) const;
    void set(std::string_view section, std::string_view key, std::string value);
    // Every value of `other` set over this file's (its plain keys).
    void apply(const IniFile& other);
    // The file as text, "[section]" then "Key=Value" lines.
    std::string text() const;

private:
    struct Entry {
        std::string key;  // as written, without an index
        int index = -1;   // Key[i]=
        std::string value;
    };
    std::map<std::string, std::vector<Entry>> sections_;  // lower-cased section name
};

}  // namespace lapifors::unreal
