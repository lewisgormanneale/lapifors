#include "vm/names.h"

#include <mutex>
#include <unordered_map>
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

NameId intern(std::string_view text) {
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
