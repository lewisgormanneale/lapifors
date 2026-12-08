#include "vm/names.h"

#include <mutex>
#include <unordered_map>
#include <cstdint>
#include <deque>

#include "platform/text.h"

namespace lapifors::vm {

namespace {

struct Table {
    std::deque<std::string> texts{"None"};  // deque: references stay valid
    std::unordered_map<std::string, NameId> index{{"none", 0}};
    std::mutex mutex;
};

Table& table() {
    static Table t;
    return t;
}

}  // namespace

static NameId intern_slow(std::string_view text);

NameId intern(std::string_view text) {
    // Most names come from string literals in the engine's C++ (prop(o,
    // "Location") every tick), so a small per-thread cache keyed by where the
    // text lives skips lower-casing, hashing and the lock. The text is compared
    // too, so a reused buffer with other text misses.
    struct Entry { const char* data = nullptr; std::size_t size = 0; std::string copy; NameId id = 0; };
    thread_local Entry cache[512];
    Entry& e = cache[((reinterpret_cast<std::uintptr_t>(text.data()) >> 2) ^ text.size()) & 511];
    if (e.data == text.data() && e.size == text.size() && std::string_view(e.copy) == text) return e.id;
    const NameId id = intern_slow(text);
    e.data = text.data();
    e.size = text.size();
    e.copy.assign(text);
    e.id = id;
    return id;
}

static NameId intern_slow(std::string_view text) {
    Table& t = table();
    std::lock_guard lock(t.mutex);
    std::string key = to_lower(text);
    if (auto it = t.index.find(key); it != t.index.end()) return it->second;
    const auto id = static_cast<NameId>(t.texts.size());
    t.texts.emplace_back(text);
    t.index.emplace(std::move(key), id);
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
    auto it = t.index.find(to_lower(text));
    return it == t.index.end() ? -1 : it->second;
}

}  // namespace lapifors::vm
