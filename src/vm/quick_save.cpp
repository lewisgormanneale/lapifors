// Quick save and quick load (Lapifors' own; off unless the Quick Save option
// is on). F5 saves the game where the player stands and F8 loads it again,
// one quick save for each of the game's six games. The original saves only
// at save books (and at each level's start); F5 and F8 are unbound in its
// User.ini, and a binding the player gives them wins.
//
// The save is the game's own: the player controller's SaveSlottedGame, as a
// save book calls it, to a slot of its own (kQuickSlot), so the game's
// side effects of saving happen as they do at a save book.

#include <filesystem>

#include "vm/game_engine.h"
#include "vm/names.h"

namespace lapifors::vm {

namespace {
constexpr int kF5 = 0x74, kF8 = 0x77;  // EInputKey IK_F5, IK_F8
constexpr int kQuickSlot = 90;         // the game uses 0 (level start) and 1 (save book)
}  // namespace

int GameEngine::quick_save_id() {
    // As SaveSlottedGame numbers it: the game's user id * 100 + slot.
    Object* gc = gui_.controller;
    if (!gc || !rt_.find_function(gc, intern("GetCurrentUserID"))) return -1;
    return rt_.call(gc, "GetCurrentUserID", {}).as_int() * 100 + kQuickSlot;
}

bool GameEngine::quick_save_key(int key, int action) {
    if ((key != kF5 && key != kF8) || !enhanced_.settings.quick_save) return false;
    if (!key_binding(key).empty()) return false;  // the player's own binding for the key
    if (action != 1) return true;
    if (!world_ || !player_ || gui_.active()) return true;
    const int id = quick_save_id();
    if (id < 0) return true;
    if (key == kF5) {
        Object* pawn = rt_.prop(player_, "Pawn").o;
        if (cutscene_running() || !pawn || rt_.prop(pawn, "Health").as_int() <= 0) {
            show_notice("You can't quick save now");
            return true;
        }
        const int slot = kQuickSlot;
        if (Function* fn = rt_.find_function(player_, intern("SaveSlottedGame")))
            rt_.call(player_, fn, {Value::integer(slot), Value::boolean(false)});
        if (!rt_.prop(player_, "bQueuedToSaveGame").as_bool()) show_notice("You can't quick save now");
        else show_notice("Quick saved");
    } else {
        std::error_code ec;
        save_files_settled();
        if (!std::filesystem::exists(rt_.save_file(id), ec)) {
            show_notice("No quick save yet");
            return true;
        }
        exec("loadgame " + std::to_string(id));
    }
    return true;
}

}  // namespace lapifors::vm
