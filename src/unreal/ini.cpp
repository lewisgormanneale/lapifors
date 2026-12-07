#include "unreal/ini.h"

#include <fstream>
#include <iterator>

#include "platform/text.h"

namespace lapifors::unreal {

namespace {

// The file as UTF-8 text.
std::string decode(std::string_view b) {
    std::string out;
    if (b.size() >= 2 && static_cast<unsigned char>(b[0]) == 0xFF && static_cast<unsigned char>(b[1]) == 0xFE) {
        out.reserve(b.size() / 2);
        for (std::size_t i = 2; i + 1 < b.size(); i += 2) {
            char32_t c = static_cast<unsigned char>(b[i]) | (static_cast<unsigned char>(b[i + 1]) << 8);
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < b.size()) {
                const char32_t lo = static_cast<unsigned char>(b[i + 2]) | (static_cast<unsigned char>(b[i + 3]) << 8);
                if (lo >= 0xDC00 && lo < 0xE000) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                    i += 2;
                }
            }
            append_utf8(out, c);
        }
        return out;
    }
    if (b.size() >= 3 && b.substr(0, 3) == "\xEF\xBB\xBF") return std::string(b.substr(3));
    out.reserve(b.size());
    for (char c : b) append_utf8(out, static_cast<unsigned char>(c));  // Latin-1
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

// "Key[3]" -> ("Key", 3)
std::pair<std::string, int> split_index(std::string_view key) {
    if (!key.empty() && key.back() == ']') {
        const auto open = key.rfind('[');
        if (open != std::string_view::npos && open + 2 <= key.size()) {
            const std::string num(key.substr(open + 1, key.size() - open - 2));
            if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos)
                return {std::string(trim(key.substr(0, open))), std::stoi(num)};
        }
    }
    return {std::string(key), -1};
}

// Values may be quoted: "text" -> text.
std::string unquote(std::string_view v) {
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
    return std::string(v);
}

}  // namespace

std::optional<IniFile> IniFile::load(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parse(bytes);
}

IniFile IniFile::parse(std::string_view bytes) {
    IniFile ini;
    const std::string text = decode(bytes);
    std::vector<Entry>* section = nullptr;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string_view line = trim(std::string_view(text).substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = &ini.sections_[to_lower(trim(line.substr(1, line.size() - 2)))];
            continue;
        }
        const auto eq = line.find('=');
        if (!section || eq == std::string_view::npos) continue;
        auto [key, index] = split_index(trim(line.substr(0, eq)));
        section->push_back(Entry{std::move(key), index, unquote(trim(line.substr(eq + 1)))});
    }
    return ini;
}

std::optional<std::string> IniFile::get(std::string_view section, std::string_view key) const {
    auto it = sections_.find(to_lower(section));
    if (it == sections_.end()) return std::nullopt;
    for (const Entry& e : it->second)
        if (iequals(e.key, key) && e.index <= 0) return e.value;
    return std::nullopt;
}

std::vector<std::string> IniFile::get_all(std::string_view section, std::string_view key) const {
    std::vector<std::string> out;
    auto it = sections_.find(to_lower(section));
    if (it == sections_.end()) return out;
    for (const Entry& e : it->second) {
        if (!iequals(e.key, key)) continue;
        if (e.index < 0) {
            out.push_back(e.value);
        } else if (e.index < 4096) {
            if (out.size() <= static_cast<std::size_t>(e.index)) out.resize(static_cast<std::size_t>(e.index) + 1);
            out[static_cast<std::size_t>(e.index)] = e.value;
        }
    }
    return out;
}

bool IniFile::has_section(std::string_view section) const { return sections_.count(to_lower(section)) != 0; }

void IniFile::apply(const IniFile& other) {
    for (const auto& [section, entries] : other.sections_)
        for (const Entry& e : entries)
            if (e.index <= 0) set(section, e.key, e.value);
}

std::string IniFile::text() const {
    std::string out;
    for (const auto& [section, entries] : sections_) {
        out += "[" + section + "]\n";
        for (const Entry& e : entries)
            out += e.key + (e.index >= 0 ? "[" + std::to_string(e.index) + "]" : std::string()) + "=" + e.value + "\n";
        out += "\n";
    }
    return out;
}

void IniFile::set(std::string_view section, std::string_view key, std::string value) {
    auto& entries = sections_[to_lower(section)];
    for (Entry& e : entries) {
        if (iequals(e.key, key) && e.index <= 0) {
            e.value = std::move(value);
            return;
        }
    }
    entries.push_back(Entry{std::string(key), -1, std::move(value)});
}

}  // namespace lapifors::unreal
