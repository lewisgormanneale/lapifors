#include "vm/names.h"

#include <mutex>
#include <unordered_map>
#include <deque>

#include "platform/text.h"

namespace lapifors::vm {

namespace {

inline char fast_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// Case-insensitive hashing and comparison, so a lookup needs no lower-case copy.
struct NoCaseHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view s) const {
        std::size_t h = 1469598103934665603ull;
        for (char c : s) h = (h ^ static_cast<unsigned char>(fast_lower(c))) * 1099511628211ull;
        return h;
    }
};
struct NoCaseEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (fast_lower(a[i]) != fast_lower(b[i])) return false;
        return true;
    }
};

struct Table {
    std::deque<std::string> texts{"None"};  // deque: references stay valid
    std::unordered_map<std::string, NameId, NoCaseHash, NoCaseEqual> index{{"none", 0}};
    std::mutex mutex;
};

Table& table() {
    static Table t;
    return t;
}

}  // namespace

NameId intern(std::string_view text) {
    Table& t = table();
    std::lock_guard lock(t.mutex);
    if (auto it = t.index.find(text); it != t.index.end()) return it->second;
    const auto id = static_cast<NameId>(t.texts.size());
    t.texts.emplace_back(text);
    t.index.emplace(to_lower(text), id);
    return id;
}

const std::string& name_text(NameId id) {
    Table& t = table();
    std::lock_guard lock(t.mutex);
    if (id < 0 || static_cast<std::size_t>(id) >= t.texts.size()) return t.texts[0];
    return t.texts[static_cast<std::size_t>(id)];
}

NameId find_name(std::string_view text) {
    Table& t = table();
    std::lock_guard lock(t.mutex);
    auto it = t.index.find(text);
    return it == t.index.end() ? -1 : it->second;
}

}  // namespace lapifors::vm
