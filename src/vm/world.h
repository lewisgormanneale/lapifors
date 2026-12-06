#pragma once

// A running level: its actors, the game time, timers and the per-frame tick,
// plus the native functions of Engine's Actor-side classes that need them.

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "vm/runtime.h"

namespace lapifors::vm {

struct World {
    explicit World(Runtime& r);

    Runtime& rt;
    std::vector<Object*> actors;  // live actors, in spawn order
    Object* level = nullptr;      // the LevelInfo
    Object* game = nullptr;       // the GameInfo
    std::string map_name;         // e.g. "HP_Preamble"
    Class* actor_class = nullptr;
    Object* world_info = nullptr;  // Level.WorldInfo, kept across levels
    bool begun_play = false;       // spawning runs begin-play events only after this


    // Loads a map's actors from its package and starts play (BeginPlay events).
    // `options` is the URL's options ("?Name=Harry?GameState=..."), for InitGame.
    bool load_map(const std::filesystem::path& map, std::string& error, const std::string& options = "");
    // Advances time: timers, Tick events and state code.
    void tick(float dt);

    Object* spawn(Class* cls, Object* owner, NameId tag, const Value* location, const Value* rotation, Object* spawner);
    bool destroy(Object* actor);

    // A property by name (cached per class); a dummy if the class has none.
    Value& prop(Object* o, std::string_view name);
    Property* find_prop(Class* c, NameId name);

private:
    bool ticked_ = false;
    Class* player_controller_class_ = nullptr;
    std::map<std::pair<Class*, NameId>, Property*> prop_cache_;
    void begin_play(Object* a);
    void assign_location(Object* a, const Value& v);
};

// Registers the Engine natives that need a World (Actor, Controller, Pawn, ...).
void register_engine_natives(Runtime& rt);

}  // namespace lapifors::vm
