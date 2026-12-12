#include "vm/game_engine.h"

#include <chrono>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>

#include "platform/paths.h"
#include "unreal/sound.h"
#include "platform/text.h"

namespace lapifors::vm {

namespace {
// Debug logs, switched on by environment variables (read once: some are
// asked many times a tick).
const bool kInputLog = std::getenv("LAPIFORS_INPUT_LOG") != nullptr;

std::string trim(std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return std::string(s);
}

// First word, and the rest.
std::pair<std::string, std::string> split_word(std::string_view s) {
    std::string t = trim(s);
    const auto sp = t.find(' ');
    if (sp == std::string::npos) return {t, ""};
    return {t.substr(0, sp), trim(std::string_view(t).substr(sp + 1))};
}

}  // namespace

GameEngine::GameEngine(Runtime& rt) : rt_(rt), sound_(rt, mixer_), canvas_(rt), gui_(rt, canvas_) {
    register_caption_hooks();
    enhanced_.on_change = [this](const std::string& key) {
        if (key == "VoiceVolume") sound_.reload_settings();
    };
    rt.canvas = &canvas_;
    rt.console_command = [this](std::string_view c) { return exec(c); };
    rt.player_command = [this](std::string_view c) { exec_player_command(c); };
    rt.play_sound = [this](const SoundRequest& r) {
        if (fast_forwarding_) return;  // a skipped cutscene runs silently
        if (on_sound) on_sound(r);
        if (media::Mixer::Clip clip = sound_clip(r.sound)) sound_.play(r, std::move(clip));
    };
    rt.stop_sound = [this](Object* actor, Object* sound) { sound_.stop(actor, sound); };
    rt.sound_duration = [this](Object* sound) {
        const media::Mixer::Clip clip = sound_clip(sound);
        return clip ? static_cast<float>(clip->seconds()) : 0.0f;
    };
    rt.play_music = [this](const std::string& song, float fade_in, bool loop, bool stab) {
        return play_music(song, fade_in, loop, stab);
    };
    rt.stop_music = [this](int handle, float fade_out) { stop_music(handle, fade_out); };
    rt.stop_all_music = [this](float fade_out) {
        while (!music_playing_.empty()) stop_music(music_playing_.begin()->first, fade_out);
    };
    // Movies are Bink files in the game's Movies folder, played through FFmpeg.
    using Args = std::vector<Value*>;
    // FindCurrentMusic(out string): the song playing now (a saved game
    // remembers it and starts it again when loaded).
    rt.register_native("Actor", "FindCurrentMusic", [this](Frame&, Object*, Args& a, Value&) {
        *a[0] = Value::string(music_playing_.count(current_song_handle_) ? current_song_ : std::string());
    });
    // ClientTravel(URL, TravelType, bItems): go to another level; "?restart"
    // plays the current one again from its start (after Harry dies).
    rt.register_native("PlayerController", "ClientTravel", [this](Frame&, Object*, Args& a, Value&) {
        std::string url = a[0]->s;
        if (url.empty()) return;
        if (url[0] == '?') {
            if (!world_) return;
            const std::string lower = to_lower(url);
            if (lower.find("?restart") == 0) url = url.substr(8);
            url = world_->map_name + url;
        }
        pending_travel_ = url;
    });
    rt.register_native("Movie", "Play", [this](Frame&, Object* self, Args& a, Value&) {
        movies_.erase(std::remove_if(movies_.begin(), movies_.end(), [&](const auto& m) { return m->object == self; }),
                      movies_.end());
        auto pm = std::make_unique<PlayingMovie>();
        pm->object = self;
        pm->loop = a.size() > 2 && a[2]->as_bool();
        const std::filesystem::path file = find_movie(a[0]->s);
        std::string error;
        if (!file.empty()) pm->movie = media::Movie::open(file, error);
        else error = "not found";
        if (!pm->movie) {
            // A movie that cannot be found or decoded: the original engine
            // reports it as not playing, which scripts check for.
            if (rt_.log) rt_.log("movie " + a[0]->s + ": " + error);
            rt_.prop(self, "FMovie") = Value::integer(0);
            return;
        }
        if (a.size() < 2 || a[1]->as_bool()) play_movie_sound(*pm);
        rt_.prop(self, "FMovie") = Value::integer(1);
        movies_.push_back(std::move(pm));
    });
    rt.register_native("Movie", "IsPlaying", [this](Frame&, Object* self, Args&, Value& r) {
        r = Value::boolean(playing(self) != nullptr);
    });
    rt.register_native("Movie", "IsPaused", [this](Frame&, Object* self, Args&, Value& r) {
        PlayingMovie* m = playing(self);
        r = Value::boolean(m && m->paused);
    });
    rt.register_native("Movie", "Pause", [this](Frame&, Object* self, Args& a, Value&) {
        if (PlayingMovie* m = playing(self)) m->paused = a[0]->as_bool();
    });
    rt.register_native("Movie", "StopNow", [this](Frame&, Object* self, Args&, Value&) {
        movies_.erase(std::remove_if(movies_.begin(), movies_.end(), [&](const auto& m) { return m->object == self; }),
                      movies_.end());
        rt_.prop(self, "FMovie") = Value::integer(0);
    });
    rt.register_native("Movie", "StopAtEnd", [this](Frame&, Object* self, Args&, Value&) {
        if (PlayingMovie* m = playing(self)) m->stop_at_end = true;
    });
    rt.register_native("Movie", "GetWidth", [this](Frame&, Object* self, Args&, Value& r) {
        PlayingMovie* m = playing(self);
        r = Value::integer(m && m->movie ? m->movie->width() : 0);
    });
    rt.register_native("Movie", "GetHeight", [this](Frame&, Object* self, Args&, Value& r) {
        PlayingMovie* m = playing(self);
        r = Value::integer(m && m->movie ? m->movie->height() : 0);
    });
}

GameEngine::~GameEngine() {
    rt_.console_command = nullptr;
    rt_.player_command = nullptr;
    rt_.canvas = nullptr;
    rt_.gui = nullptr;
}

bool GameEngine::start(const std::filesystem::path& map, std::string& error, const std::string& options, const TravelInfo* travel) {
    maps_dir_ = map.parent_path();
    map_path_ = map;
    // The old level goes first: its movies and sounds, then its actors.
    movies_.clear();
    sound_.clear_level();
    Object* world_info = world_ ? world_->world_info : nullptr;  // the game's state carries over
    world_.reset();
    world_ = std::make_unique<World>(rt_);
    world_->world_info = world_info;
    if (!world_->load_map(map, error, options)) return false;
    if (!viewport_) create_viewport();
    if (!login(error, options)) return false;
    if (travel) accept_travel(*travel);
    // KW's persistent data: once a level has loaded and the player is in,
    // every actor restores what it saved before the last travel (its
    // PersistentStore, carried by the inventory carrier pawn; the player's
    // pawn also gets its starting inventory, such as the wand, here).
    for (const char* event : {"PrePersistentDataRestored", "RestorePersistentData", "PostPersistentDataRestored"})
        for (Object* a : std::vector<Object*>(world_->actors))
            if (!rt_.prop(a, "bDeleteMe").as_bool()) rt_.call(a, event, {});
    if (gui_.controller) rt_.call(gui_.controller, "NotifyLevelChange", {});
    if (console_) rt_.call(console_, "NotifyLevelChange", {});
    first_tick_ = true;
    loaded_from_save_ = false;
    from_save_level_ = false;
    ++level_serial_;
    dev_.level_changed();
    return true;
}

namespace {

constexpr std::uint32_t kTravelProperty = 0x10000;  // CPF_Travel

// Whether a value refers to an actor (which stays behind in the old level).
bool refers_to_actor(Runtime& rt, const Value& v) {
    static Class* actor = nullptr;
    if (!actor) actor = rt.find_class("Engine", "Actor");
    if ((v.type == ValueType::Object || v.type == ValueType::Delegate) && v.o && actor && v.o->is_a(actor)) return true;
    for (const Value& e : v.elems)
        if (refers_to_actor(rt, e)) return true;
    return false;
}

GameEngine::Traveller traveller_of(Runtime& rt, Object* o) {
    GameEngine::Traveller t;
    t.cls = o->cls;
    for (Property* p : o->cls->properties) {
        if (!(p->flags & kTravelProperty)) continue;
        for (int i = 0; i < p->array_dim; ++i) {
            const Value& v = rt.property_ref(o, *p, i);
            if (!refers_to_actor(rt, v)) t.props.push_back({{p, i}, v});
        }
    }
    return t;
}

}  // namespace

// As the engine did on a travel with items (LevelInfo.bNextItems): the
// inventory carrier and its inventory export themselves (TravelExporting)
// and their travel properties go along.
GameEngine::TravelInfo GameEngine::collect_travel() {
    TravelInfo out;
    if (!world_ || !world_->level || !rt_.prop(world_->level, "bNextItems").as_bool()) return out;
    Object* carrier = rt_.prop(world_->level, "InventoryCarrierPawn").o;
    if (!carrier || !carrier->cls) return out;
    rt_.call(carrier, "TravelExporting", {});
    out.carrier = traveller_of(rt_, carrier);
    int guard = 0;
    for (Object* inv = rt_.prop(carrier, "Inventory").o; inv && guard < 256; inv = rt_.prop(inv, "Inventory").o, ++guard) {
        if (!inv->cls || rt_.prop(inv, "bDeleteMe").as_bool()) continue;
        rt_.call(inv, "TravelExporting", {});
        out.items.push_back(traveller_of(rt_, inv));
    }
    if (rt_.log) rt_.log("travel: " + std::to_string(out.items.size()) + " inventory items go along");
    return out;
}

// In the new level: the carrier takes the travel properties, each item is
// spawned for it (TravelPreAccept gives it to the carrier), then all get
// TravelPostAccept.
void GameEngine::accept_travel(const TravelInfo& travel) {
    if (!travel.carrier.cls || !world_->level) return;
    Object* carrier = rt_.prop(world_->level, "InventoryCarrierPawn").o;
    if (!carrier) {
        if (rt_.log) rt_.log("travel: the new level has no inventory carrier");
        return;
    }
    if (carrier->cls == travel.carrier.cls)
        for (const auto& [where, v] : travel.carrier.props) rt_.property_ref(carrier, *where.first, where.second) = v;
    std::vector<Object*> items;
    for (const Traveller& t : travel.items) {
        Object* inv = world_->spawn(t.cls, carrier, 0, nullptr, nullptr, carrier);
        if (!inv) continue;
        for (const auto& [where, v] : t.props) rt_.property_ref(inv, *where.first, where.second) = v;
        rt_.call(inv, "TravelPreAccept", {});
        items.push_back(inv);
    }
    for (Object* inv : items)
        if (!rt_.prop(inv, "bDeleteMe").as_bool()) rt_.call(inv, "TravelPostAccept", {});
    rt_.call(carrier, "TravelPostAccept", {});
}

ObjectMap<std::string> GameEngine::engine_objects() const {
    ObjectMap<std::string> out;
    if (viewport_) out[viewport_] = "Viewport";
    if (master_) out[master_] = "InteractionMaster";
    if (console_) out[console_] = "Console";
    if (gui_.controller) out[gui_.controller] = "GUIController";
    if (canvas_object_) out[canvas_object_] = "Canvas";
    return out;
}

// The engine saved after the tick in which a controller asked: PreSaveGame
// on every actor, the level written to the slot, PostSaveGame, then the
// controller's follow-up command (copying the save to another slot).
void GameEngine::save_queued_game() {
    if (!world_) return;
    Object* controller = viewport_ ? rt_.prop(viewport_, "Actor").o : nullptr;
    if (!controller || !rt_.prop(controller, "bQueuedToSaveGame").as_bool()) return;
    rt_.prop(controller, "bQueuedToSaveGame") = Value::boolean(false);
    const int slot = rt_.prop(controller, "iSaveSlotID").as_int();
    if (is_inside_lapifors_repo(rt_.save_dir)) {
        if (rt_.log) rt_.log("save: not saving inside the Lapifors source folder");
        return;
    }
    // Unreal's SaveGame shows the save on screen: LevelInfo.LevelAction is
    // LEVACT_Saving (2) while it saves, and the HUD's DrawLevelAction draws
    // its "Saving" title. Saving here takes a moment, so the title stays up
    // for kSavingTitleSeconds (about as long as the original's save took).
    if (world_->level) rt_.prop(world_->level, "LevelAction") = Value::byte(2);
    saving_title_left_ = kSavingTitleSeconds;
    for (Object* a : std::vector<Object*>(world_->actors)) rt_.call(a, "PreSaveGame", {});
    std::string error;
    if (!world_->save_game(rt_.save_file(slot), engine_objects(), error) && rt_.log) rt_.log("save: " + error);
    for (Object* a : std::vector<Object*>(world_->actors)) rt_.call(a, "PostSaveGame", {});
    Value& more = rt_.prop(controller, "AdditionalSaveGameCommand");
    if (more.type == ValueType::String && !more.s.empty()) {
        const std::string command = more.s;
        more = Value::string("");
        exec(command);
    }
}

bool GameEngine::load_game(int slot) {
    for (const std::string& e : save_files_settled())
        if (rt_.log) rt_.log("save: " + e);
    std::map<std::string, Object*> by_name;
    for (const auto& [o, n] : engine_objects()) by_name[n] = o;
    movies_.clear();
    auto loaded = std::make_unique<World>(rt_);
    std::string error;
    if (!loaded->load_game(rt_.save_file(slot), maps_dir_, by_name, error)) {
        if (rt_.log) rt_.log("load: " + error);
        rt_.world = world_.get();  // keep playing the level there was
        return false;
    }
    world_ = std::move(loaded);
    // The local player's controller is the one with the viewport.
    player_ = nullptr;
    Class* pc = rt_.find_class("Engine", "PlayerController");
    for (Object* a : world_->actors)
        if (pc && a->is_a(pc) && rt_.prop(a, "Player").o == viewport_) player_ = a;
    if (viewport_) rt_.prop(viewport_, "Actor") = Value::object(player_);
    for (const auto& e : std::filesystem::directory_iterator(maps_dir_))
        if (iequals(path_to_utf8(e.path().stem()), world_->map_name)) map_path_ = e.path();
    if (gui_.controller) rt_.call(gui_.controller, "NotifyLevelChange", {});
    if (console_) rt_.call(console_, "NotifyLevelChange", {});
    first_tick_ = true;
    loaded_from_save_ = true;
    from_save_level_ = true;
    ++level_serial_;
    dev_.level_changed();
    return true;
}

void GameEngine::create_viewport() {
    Class* viewport_class = rt_.intrinsic_class("Viewport");
    viewport_ = rt_.new_object(viewport_class, nullptr, intern("Viewport0"));
    master_ = rt_.new_object(rt_.find_class("Engine", "InteractionMaster"), nullptr, intern("InteractionMaster0"));
    rt_.prop(viewport_, "InteractionMaster") = Value::object(master_);
    canvas_object_ = rt_.new_object(rt_.find_class("Engine", "Canvas"), nullptr, intern("Canvas0"));
    rt_.prop(canvas_object_, "Viewport") = Value::object(viewport_);
    // The console and the menu controller are interactions of the viewport.
    const auto console_class = rt_.config().get("Engine.Engine", "Console").value_or("Engine.Console");
    const auto gui_class = rt_.config().get("Engine.Engine", "GUIController").value_or("GUI.GUIController");
    auto add = [&](const std::string& cls) {
        return rt_.call(master_, "AddInteraction", {Value::string(cls), Value::object(viewport_)}).o;
    };
    console_ = add(console_class);
    rt_.prop(viewport_, "Console") = Value::object(console_);
    if (Object* gui = add(gui_class)) {
        rt_.prop(viewport_, "GUIController") = Value::object(gui);
        gui_.controller = gui;
        rt_.call(gui, "InitializeController", {});
        rt_.call(gui, "AutoLoadMenus", {});
    }
}

bool GameEngine::login(std::string& error, const std::string& options) {
    Object* game = world_->game;
    if (!game) {
        error = "the map has no game";
        return false;
    }
    Function* fn = rt_.find_function(game, intern("Login"));
    if (!fn) {
        error = "the game has no Login";
        return false;
    }
    player_ = rt_.call(game, fn, {Value::string(""), Value::string("?Name=Player" + options), Value::string("")}).o;
    if (!player_) {
        error = "login failed: no player controller";
        return false;
    }
    rt_.prop(player_, "Player") = Value::object(viewport_);
    rt_.prop(viewport_, "Actor") = Value::object(player_);
    rt_.call(player_, "InitInputSystem", {});
    rt_.call(game, "PostLogin", {Value::object(player_)});
    return true;
}

GameEngine::View GameEngine::compute_view() {
    View v;
    if (!player_) return v;
    Function* fn = rt_.find_function(player_, intern("PlayerCalcView"));
    if (!fn || fn->params.size() < 3) return v;
    std::vector<Value> args;
    for (const Property* p : fn->params) args.push_back(p->default_value());
    rt_.call_out(player_, "PlayerCalcView", args);
    const Value& loc = args[1];
    const Value& rot = args[2];
    if (loc.elems.size() < 3 || rot.elems.size() < 3) return v;
    constexpr float kRotToRad = 3.14159265358979f / 32768.0f;
    for (int i = 0; i < 3; ++i) {
        v.location[static_cast<std::size_t>(i)] = loc.elems[static_cast<std::size_t>(i)].as_float();
        // Rotators wrap at 65536; keep them signed.
        const auto r = static_cast<std::int16_t>(rot.elems[static_cast<std::size_t>(i)].as_int() & 0xFFFF);
        v.rotation[static_cast<std::size_t>(i)] = static_cast<float>(r) * kRotToRad;
    }
    const float fov = rt_.prop(player_, "FovAngle").as_float();
    v.fov = fov > 1 && fov < 170 ? fov : 90;
    v.valid = true;
    // Until the game's own camera works everywhere, a view at the origin means
    // it has not been placed: look from the player's eyes instead.
    if (v.location == std::array<float, 3>{0, 0, 0}) {
        Object* pawn = rt_.prop(player_, "Pawn").o;
        if (!pawn) return View{};
        const Value& pl = rt_.prop(pawn, "Location");
        const Value& pr = rt_.prop(player_, "Rotation");
        if (pl.elems.size() < 3 || pr.elems.size() < 3) return View{};
        for (int i = 0; i < 3; ++i) {
            v.location[static_cast<std::size_t>(i)] = pl.elems[static_cast<std::size_t>(i)].as_float();
            const auto r = static_cast<std::int16_t>(pr.elems[static_cast<std::size_t>(i)].as_int() & 0xFFFF);
            v.rotation[static_cast<std::size_t>(i)] = static_cast<float>(r) * kRotToRad;
        }
        v.location[2] += rt_.prop(pawn, "BaseEyeHeight").as_float();
    }
    return v;
}

std::vector<GameEngine::DebugShape> GameEngine::debug_shapes() {
    std::vector<DebugShape> out;
    if (!world_) return out;
    Class* pawn_class = rt_.find_class("Engine.Pawn");
    Class* trigger_class = rt_.find_class("Engine.Triggers");
    Object* hero = player_ ? rt_.prop(player_, "Pawn").o : nullptr;
    for (Object* a : world_->actors) {
        if (!a) continue;
        DebugShape d;
        if (a == hero) d.kind = DebugShape::Player;
        else if (pawn_class && a->is_a(pawn_class)) d.kind = DebugShape::Pawn;
        else if (trigger_class && a->is_a(trigger_class)) d.kind = DebugShape::Trigger;
        else continue;
        if (d.kind == DebugShape::Trigger && !rt_.prop(a, "bCollideActors").as_bool()) continue;
        const Value& l = rt_.prop(a, "Location");
        const Value& r = rt_.prop(a, "Rotation");
        if (l.elems.size() < 3) continue;
        for (std::size_t i = 0; i < 3; ++i) d.location[i] = l.elems[i].as_float();
        if (r.elems.size() >= 2)
            d.yaw = static_cast<float>(static_cast<std::int16_t>(r.elems[1].as_int() & 0xFFFF)) * (3.14159265358979f / 32768.0f);
        d.radius = rt_.prop(a, "CollisionRadius").as_float();
        d.height = rt_.prop(a, "CollisionHeight").as_float();
        if (d.radius <= 0 || d.height <= 0) continue;
        out.push_back(d);
    }
    return out;
}

void GameEngine::travel(const std::string& url) {
    // "?LOAD=N": a saved game instead of a map.
    {
        const std::string lower = to_lower(url);
        if (const auto at = lower.find("?load="); at != std::string::npos) {
            load_game(std::atoi(url.c_str() + at + 6));
            return;
        }
    }
    std::string map = url.substr(0, url.find('?'));
    if (map.empty()) return;
    if (!ends_with_icase(map, ".unr")) map += ".unr";
    std::filesystem::path path;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(maps_dir_, ec))
        if (iequals(path_to_utf8(e.path().filename()), map)) path = e.path();
    if (path.empty()) {
        if (rt_.log) rt_.log("travel: no map " + map);
        return;
    }
    std::string error;
    const auto q = url.find('?');
    const TravelInfo carried = collect_travel();
    if (!start(path, error, q == std::string::npos ? std::string() : url.substr(q), &carried) && rt_.log)
        rt_.log("travel to " + map + ": " + error);
}

bool GameEngine::cutscene_running() const {
    if (!world_) return false;
    Class* cut = rt_.find_class("KWGame.KWCutScene");
    if (!cut) return false;
    for (Object* a : world_->actors)
        if (a && a->is_a(cut) && rt_.prop(a, "bInCutScene").as_bool() && !rt_.prop(a, "bDeleteMe").as_bool()) return true;
    return false;
}

void GameEngine::tick(float dt) {
    if (fast_forwarding_) {
        // In the game's own tick size: 60 ticks a frame headless, or as many
        // as the frame's time budget allows; at most 10 minutes of game time.
        constexpr float kStep = 1.0f / 30.0f;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; fast_forwarding_; ++i) {
            if (fast_forward_budget_ms_ <= 0 ? i >= 60
                                              : std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() >=
                                                    fast_forward_budget_ms_)
                break;
            if (!cutscene_running() || ++fast_forward_steps_ > 18000) {
                fast_forwarding_ = false;
                break;
            }
            tick_once(kStep);
        }
        if (fast_forwarding_) return;
        fast_forward_steps_ = 0;
        sound_.stop_effects();  // as the game's bypass (ConsoleCommand "stopsounds")
    }
    tick_once(dt);
}

void GameEngine::tick_once(float dt) {
    // A song that does not loop is over once it has played through: it is no
    // longer the current music (FindCurrentMusic, so a saved game does not
    // start it again when loaded).
    for (auto it = music_playing_.begin(); it != music_playing_.end();) {
        Song& song = it->second;
        if (song.left < 0 || (song.left -= dt) > 0) {
            ++it;
            continue;
        }
        const int handle = it->first;
        it = music_playing_.erase(it);
        if (on_music_stop) on_music_stop(handle, 0);
    }
    if (!pending_travel_.empty()) {
        const std::string url = std::move(pending_travel_);
        pending_travel_.clear();
        travel(url);
    }
    // Input axes are made afresh each frame from the keys held down.
    if (Object* controller = viewport_ ? rt_.prop(viewport_, "Actor").o : nullptr) {
        for (Object* o : {controller, rt_.prop(controller, "PlayerInput").o}) {
            if (!o || !o->cls) continue;
            for (Property* p : o->cls->properties)
                if ((p->flags & kInput) && p->kind == PropKind::Float && static_cast<std::size_t>(p->slot) < o->props.size())
                    o->props[static_cast<std::size_t>(p->slot)] = Value::flt(0);
        }
        apply_held_axes();
    }
    // The dev tools menu holds the game still while it is open.
    dev_.before_world_tick(dt);
    const bool held_still = dev_.is_open();
    if (held_still) look_dx_ = look_dy_ = 0;
    // Mouse movement since the last tick, as axis input (up is positive Y).
    if (look_dx_ != 0 || look_dy_ != 0) {
        const float dx = look_dx_, dy = look_dy_;
        look_dx_ = look_dy_ = 0;
        constexpr int kAxis = 4;  // IST_Axis
        if (dx != 0) key_event(input_key("MouseX"), kAxis, dx);
        if (dy != 0) key_event(input_key("MouseY"), kAxis, -dy);
    }
    // Before a level's first tick, the player's controller hears whether it
    // came from a saved game (a new level saves itself to slot 0 then).
    if (first_tick_ && player_) {
        first_tick_ = false;
        rt_.call(player_, "OnEnginePreFirstTick", {Value::boolean(loaded_from_save_)});
    }
    if (world_ && !held_still) {
        world_->tick(dt);
        // Fire textures move on with the game (UTexture::Update by level time).
        unreal::PackageSet::tick_fire_textures(dt);
    }
    dev_.after_world_tick();
    if (saving_title_left_ > 0 && (saving_title_left_ -= dt) <= 0 && world_ && world_->level &&
        rt_.prop(world_->level, "LevelAction").as_int() == 2)
        rt_.prop(world_->level, "LevelAction") = Value::byte(0);
    save_queued_game();
    view_before_ = view_;
    view_ = world_ ? compute_view() : View{};
    sound_.update(world_.get(), {view_.valid, view_.location, view_.rotation}, dt,
                  [this](Object* s) { return sound_clip(s); });
    // A server travel the game asked for (LevelInfo.NextURL) happens once its
    // countdown runs out.
    if (world_ && world_->level && pending_travel_.empty()) {
        Value& next = rt_.prop(world_->level, "NextURL");
        if (next.type == ValueType::String && !next.s.empty()) {
            Value& countdown = rt_.prop(world_->level, "NextSwitchCountdown");
            countdown = Value::flt(countdown.as_float() - dt);
            if (countdown.as_float() <= 0) {
                pending_travel_ = next.s;
                next = Value::string("");
            }
        }
    }
    if (master_) {
        rt_.call(master_, "Process_Tick", {rt_.prop(master_, "GlobalInteractions"), Value::flt(dt)});
        if (viewport_) rt_.call(master_, "Process_Tick", {rt_.prop(viewport_, "LocalInteractions"), Value::flt(dt)});
    }
    gui_.tick(dt);
    tick_captions(dt);
    for (std::size_t i = 0; i < movies_.size();) {
        PlayingMovie& m = *movies_[i];
        bool ended = false;
        if (!m.paused && m.movie && !m.movie->advance(dt)) {
            if (m.loop && !m.stop_at_end && m.movie->rewind()) {
                if (m.voice) play_movie_sound(m);
            } else {
                ended = true;
            }
        }
        if (!ended) {
            ++i;
            continue;
        }
        end_movie(m.object);
    }
    if (blend_frames) capture_poses();
}

void GameEngine::end_movie(Object* obj) {
    movies_.erase(std::remove_if(movies_.begin(), movies_.end(), [&](const auto& m) { return m->object == obj; }), movies_.end());
    rt_.prop(obj, "FMovie") = Value::integer(0);
    rt_.call(obj, "MovieEnded", {});
}

GameEngine::PlayingMovie* GameEngine::playing(Object* movie_object) {
    for (auto& m : movies_)
        if (m->object == movie_object) return m.get();
    return nullptr;
}

std::filesystem::path GameEngine::find_movie(const std::string& name) const {
    // Movies live in <game>/Movies; names are matched without regard to case.
    std::filesystem::path wanted = path_from_utf8(name);
    const std::string file = to_lower(path_to_utf8(wanted.filename()));
    std::error_code ec;
    for (const auto& dir : {maps_dir_.parent_path() / "Movies", maps_dir_.parent_path() / "movies"}) {
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            if (to_lower(path_to_utf8(e.path().filename())) == file) return e.path();
        if (!ec) break;
    }
    return {};
}

// A HUD's movie fills the screen, centred, over black (the original draws it
// at its own size, which matches the screen when the script picked the movie
// made for that resolution; others are scaled to fit).
void GameEngine::draw_movie(Object* hud, DrawList& out) {
    Object* obj = rt_.prop(hud, "Movie").o;
    PlayingMovie* m = obj ? playing(obj) : nullptr;
    if (!m || !m->movie) return;
    if (m->image_serial != m->movie->frame_serial()) {
        m->image.width = m->movie->width();
        m->image.height = m->movie->height();
        m->image.rgba = m->movie->frame();
        m->image_serial = m->movie->frame_serial();
    }
    const float W = static_cast<float>(out.width), H = static_cast<float>(out.height);
    const float mw = static_cast<float>(m->image.width), mh = static_cast<float>(m->image.height);
    const float scale = std::min(W / mw, H / mh);
    DrawItem black;
    black.w = W, black.h = H;
    black.color = {0, 0, 0, 255};
    out.items.push_back(black);
    DrawItem frame;
    frame.image = &m->image;
    frame.image_version = m->image_serial;
    frame.w = mw * scale, frame.h = mh * scale;
    frame.x = std::floor((W - frame.w) / 2), frame.y = std::floor((H - frame.h) / 2);
    frame.ul = mw, frame.vl = mh;
    out.items.push_back(frame);
}

// The player's screen flash, under the HUD: the view is scaled by
// FlashScale and FlashFog added to it. Scripts fade to and from black this
// way (cutscene fades, and the black a level starts in before it fades up).
void GameEngine::draw_screen_flash(DrawList& out) {
    const Value& scale = rt_.prop(player_, "FlashScale");
    const Value& fog = rt_.prop(player_, "FlashFog");
    const float s = scale.elems.empty() ? 1.0f : std::clamp(scale.elems[0].as_float(), 0.0f, 1.0f);
    DrawItem dim;
    dim.w = static_cast<float>(out.width), dim.h = static_cast<float>(out.height);
    if (s < 1.0f) {
        dim.color = {0, 0, 0, static_cast<std::uint8_t>(std::lround((1.0f - s) * 255.0f))};
        dim.style = kStyleAlpha;
        out.items.push_back(dim);
    }
    std::array<std::uint8_t, 4> add{0, 0, 0, 255};
    bool any = false;
    for (std::size_t k = 0; k < 3 && k < fog.elems.size(); ++k) {
        add[k] = static_cast<std::uint8_t>(std::lround(std::clamp(fog.elems[k].as_float(), 0.0f, 1.0f) * 255.0f));
        any = any || add[k];
    }
    if (any) {
        dim.color = add;
        dim.style = kStyleAdditive;
        out.items.push_back(dim);
    }
}

bool GameEngine::world_hidden() {
    if (!player_) return false;
    if (Object* hud = rt_.prop(player_, "myHUD").o)
        if (Object* movie = rt_.prop(hud, "Movie").o; movie && playing(movie)) return true;
    const Value& scale = rt_.prop(player_, "FlashScale");
    const Value& fog = rt_.prop(player_, "FlashFog");
    if (scale.elems.empty() || scale.elems[0].as_float() > 0.001f) return false;
    for (const Value& c : fog.elems)
        if (c.as_float() > 0.001f) return false;
    return true;
}

void GameEngine::draw(int width, int height, DrawList& out) {
    gui_.res_x = static_cast<float>(width);
    gui_.res_y = static_cast<float>(height);
    canvas_.begin(canvas_object_, width, height, out);
    const Value canvas = Value::object(canvas_object_);
    if (master_ && viewport_) {
        rt_.call(master_, "Process_PreRender", {rt_.prop(viewport_, "LocalInteractions"), canvas});
        rt_.call(master_, "Process_PreRender", {rt_.prop(master_, "GlobalInteractions"), canvas});
    }
    if (player_) {
        draw_screen_flash(out);
        if (Object* hud = rt_.prop(player_, "myHUD").o) {
            rt_.call(hud, "PostRender", {canvas});
            draw_caption(out);
            draw_movie(hud, out);
        }
    }
    if (master_ && viewport_) {
        rt_.call(master_, "Process_PostRender", {rt_.prop(viewport_, "LocalInteractions"), canvas});
        rt_.call(master_, "Process_PostRender", {rt_.prop(master_, "GlobalInteractions"), canvas});
    }
    gui_.draw(canvas_object_);
    dev_.draw(canvas_, canvas_object_, out);
    canvas_.end();
}

void GameEngine::key_event(int key, int action, float delta) {
    // A key let go is always forgotten, wherever its press went.
    if (action == 3) held_keys_.erase(std::remove(held_keys_.begin(), held_keys_.end(), key), held_keys_.end());
    if (dev_.key_event(key, action, delta)) return;
    // A full-screen movie (the splash screens) takes all input: Enter, Escape
    // or Space skips it, and nothing reaches the game underneath (a held mouse
    // button would start charging a spell).
    if (Object* hud = player_ ? rt_.prop(player_, "myHUD").o : nullptr) {
        Object* obj = rt_.prop(hud, "Movie").o;
        if (obj && playing(obj)) {
            if (action == 1 && (key == 13 || key == 27 || key == 32)) end_movie(obj);
            return;
        }
    }
    if (gui_.key_event(key, action, delta)) return;
    if (quick_save_key(key, action)) return;
    const bool menu_was_open = gui_.active();
    if (kInputLog) std::fprintf(stderr, "input: key %d action %d past menus\n", key, action);
    if (!master_ || !viewport_) return;
    if (Function* fn = rt_.find_function(master_, intern("Process_KeyEvent"))) {
        for (const char* list : {"LocalInteractions", "GlobalInteractions"}) {
            Object* holder = std::string_view(list) == "LocalInteractions" ? viewport_ : master_;
            if (rt_.call(master_, fn, {rt_.prop(holder, list), Value::byte(static_cast<std::uint8_t>(key)),
                                       Value::byte(static_cast<std::uint8_t>(action)), Value::flt(delta)})
                    .as_bool())
                return;
        }
    }
    if (action == 4) bound_axis(key, delta);
    else bound_key(key, action);
    // A key that opened a menu (Escape, Tab for the map) reaches that menu
    // too, as in the original engine; its pages expect to see it.
    if (!menu_was_open && gui_.active()) gui_.key_event(key, action, delta, true);
}

// ---- Key bindings ----
//
// The player's ini binds key names to commands ("W=MoveForward"), and
// Aliases[] name command lists. Of a command list, "Button X" holds the
// controller's input byte X at 1 while the key is down, "Toggle X" flips it,
// "Axis X Speed=S" adds S to the input float X every frame the key is held,
// "OnRelease C" runs C when the key comes up, and anything else is a console
// command run when the key goes down.

std::string GameEngine::key_name(int key) {
    static const Enum* keys = nullptr;
    if (!keys)
        if (Object* e = rt_.load_object("Engine.EInputKey", nullptr)) keys = rt_.enum_for(e);
    if (!keys || key < 0 || static_cast<std::size_t>(key) >= keys->values.size()) return "";
    std::string name = name_text(keys->values[static_cast<std::size_t>(key)]);
    if (name.size() > 3 && iequals(std::string_view(name).substr(0, 3), "IK_")) name = name.substr(3);
    return name;
}

std::string GameEngine::key_binding(int key) {
    const std::string name = key_name(key);
    return name.empty() ? "" : rt_.config("User").get("Engine.Input", name).value_or("");
}

// An alias's own name inside its command list is a command, not the alias
// again ("Jump" = "Jump | Axis aUp ..." runs the Jump command once).
std::vector<std::string> GameEngine::expand_aliases(std::string_view commands, std::vector<std::string> open) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= commands.size()) {
        std::size_t bar = commands.find('|', start);
        if (bar == std::string_view::npos) bar = commands.size();
        const std::string part = trim(commands.substr(start, bar - start));
        start = bar + 1;
        if (part.empty()) continue;
        // An alias: Aliases[i]=(Command="...",Alias=Name).
        std::string expansion;
        bool found = false;
        const bool expanding = std::any_of(open.begin(), open.end(), [&](const std::string& n) { return iequals(n, part); });
        if (!expanding && open.size() < 8 && part.find(' ') == std::string::npos) {
            for (const std::string& line : rt_.config("User").get_all("Engine.Input", "Aliases")) {
                if (found) break;
                const std::string* entry = &line;
                const auto a = entry->find("Alias=");
                const auto c = entry->find("Command=\"");
                if (a == std::string::npos || c == std::string::npos) continue;
                std::string alias = entry->substr(a + 6);
                alias = alias.substr(0, alias.find_first_of(",)"));
                if (!iequals(trim(alias), part)) continue;
                const auto end = entry->find('"', c + 9);
                if (end == std::string::npos) continue;
                expansion = entry->substr(c + 9, end - (c + 9));
                found = true;
            }
        }
        if (found) {
            std::vector<std::string> inner = open;
            inner.push_back(part);
            for (auto& sub : expand_aliases(expansion, std::move(inner))) out.push_back(std::move(sub));
        } else {
            out.push_back(part);
        }
    }
    return out;
}

namespace {

// The controller's input property, or its PlayerInput's.
Value* input_property(Runtime& rt, Object* controller, std::string_view name) {
    for (Object* o : {controller, controller ? rt.prop(controller, "PlayerInput").o : nullptr}) {
        if (!o || !o->cls) continue;
        if (Property* p = o->cls->find_property(intern(name)))
            if (static_cast<std::size_t>(p->slot) < o->props.size()) return &o->props[static_cast<std::size_t>(p->slot)];
    }
    return nullptr;
}

void set_button(Value& v, bool on) {
    if (v.type == ValueType::Bool) v = Value::boolean(on);
    else v = Value::byte(on ? 1 : 0);
}

}  // namespace

void GameEngine::bound_key(int key, int action) {
    if (action != 1 && action != 3) return;  // press and release
    Object* controller = viewport_ ? rt_.prop(viewport_, "Actor").o : nullptr;
    if (!controller) return;
    const std::string binding = key_binding(key);
    if (kInputLog)
        std::fprintf(stderr, "input: key %d action %d -> '%s'\n", key, action, binding.c_str());
    if (binding.empty()) return;
    if (action == 1 && std::find(held_keys_.begin(), held_keys_.end(), key) == held_keys_.end())
        held_keys_.push_back(key);
    for (const std::string& command : expand_aliases(binding)) {
        auto [verb, rest] = split_word(command);
        if (iequals(verb, "Axis")) continue;  // while held, in apply_held_axes
        if (iequals(verb, "Button")) {
            if (Value* v = input_property(rt_, controller, split_word(rest).first)) set_button(*v, action == 1);
        } else if (iequals(verb, "Toggle")) {
            if (action == 1)
                if (Value* v = input_property(rt_, controller, split_word(rest).first)) set_button(*v, !v->as_bool());
        } else if (iequals(verb, "OnRelease")) {
            if (action == 3) exec_player_command(rest);
        } else if (action == 1) {
            exec_player_command(command);
        }
    }
}

int GameEngine::input_key(std::string_view name) {
    static const Enum* keys = nullptr;
    if (!keys)
        if (Object* e = rt_.load_object("Engine.EInputKey", nullptr)) keys = rt_.enum_for(e);
    if (!keys) return -1;
    for (std::size_t i = 0; i < keys->values.size(); ++i) {
        const std::string& n = name_text(keys->values[i]);
        if (n.size() > 3 && iequals(std::string_view(n).substr(3), name)) return static_cast<int>(i);
    }
    return -1;
}

// An axis key moved (the mouse): "Axis X Speed=S" adds delta * S to the
// input float X, "Count X" counts the input byte X up.
void GameEngine::bound_axis(int key, float delta) {
    Object* controller = viewport_ ? rt_.prop(viewport_, "Actor").o : nullptr;
    if (!controller || key < 0) return;
    for (const std::string& command : expand_aliases(key_binding(key))) {
        auto [verb, rest] = split_word(command);
        auto [name, options] = split_word(rest);
        Value* v = input_property(rt_, controller, name);
        if (!v) continue;
        if (iequals(verb, "Count")) {
            *v = Value::byte(static_cast<std::uint8_t>(v->as_int() + 1));
        } else if (iequals(verb, "Axis")) {
            float speed = 1, invert = 1;
            std::istringstream words(options);
            for (std::string w; words >> w;) {
                if (w.size() > 6 && iequals(std::string_view(w).substr(0, 6), "Speed=")) speed = std::strtof(w.c_str() + 6, nullptr);
                else if (w.size() > 7 && iequals(std::string_view(w).substr(0, 7), "Invert=")) invert = std::strtof(w.c_str() + 7, nullptr);
            }
            *v = Value::flt(v->as_float() + delta * speed * invert);
        }
        if (kInputLog)
            std::fprintf(stderr, "input: axis key %d delta %g: %s -> %g\n", key, delta, command.c_str(), v->as_float());
    }
}

void GameEngine::apply_held_axes() {
    Object* controller = viewport_ ? rt_.prop(viewport_, "Actor").o : nullptr;
    if (!controller) return;
    for (int key : held_keys_) {
        for (const std::string& command : expand_aliases(key_binding(key))) {
            auto [verb, rest] = split_word(command);
            if (!iequals(verb, "Axis")) continue;
            auto [axis, options] = split_word(rest);
            float speed = 1, invert = 1;
            std::istringstream words(options);
            for (std::string w; words >> w;) {
                if (w.size() > 6 && iequals(std::string_view(w).substr(0, 6), "Speed=")) speed = std::strtof(w.c_str() + 6, nullptr);
                else if (w.size() > 7 && iequals(std::string_view(w).substr(0, 7), "Invert=")) invert = std::strtof(w.c_str() + 7, nullptr);
            }
            Value* v = input_property(rt_, controller, axis);
            if (v) *v = Value::flt(v->as_float() + speed * invert);
            if (kInputLog)
                std::fprintf(stderr, "input: %s %s = %g\n", rt_.describe(Value::object(controller)).c_str(),
                             axis.c_str(), v ? v->as_float() : -1.0);
        }
    }
}

// A command from a key or typed in the console: the player controller's exec
// functions first, then its input's, pawn's, HUD's and cheat manager's (as
// Unreal's UPlayer::Exec), then the engine's own commands.
void GameEngine::exec_player_command(std::string_view command) {
    auto [verb, rest] = split_word(command);
    if (verb.empty()) return;
    if (skip_any_cutscene_ && iequals(verb, "BypassCutscene") && world_)
        if (Class* cut = rt_.find_class("KWGame.KWCutScene"))
            for (Object* a : world_->actors)
                if (a && a->is_a(cut) && rt_.prop(a, "bInCutScene").as_bool() && rt_.prop(a, "bNoBypass").as_bool()) {
                    fast_forwarding_ = true;
                    // As the game's own bypass (KWCutScene.ForceFinish): the
                    // HUD's cutscene text shows its hourglass (on a black
                    // screen) while the cutscene is run through.
                    Object* controller = viewport_ ? rt_.prop(viewport_, "Actor").o : nullptr;
                    Object* hud = controller ? rt_.prop(controller, "myHUD").o : nullptr;
                    if (Object* text = hud && hud->cls->find_property(intern("CutTextController")) ? rt_.prop(hud, "CutTextController").o : nullptr)
                        rt_.call(text, "ShowBypass", {});
                    return;
                }
    Object* controller = viewport_ ? rt_.prop(viewport_, "Actor").o : nullptr;
    for (Object* o : {controller, controller ? rt_.prop(controller, "PlayerInput").o : nullptr,
                      controller ? rt_.prop(controller, "Pawn").o : nullptr,
                      controller ? rt_.prop(controller, "myHUD").o : nullptr,
                      controller ? rt_.prop(controller, "CheatManager").o : nullptr}) {
        if (!o) continue;
        Function* fn = rt_.find_function(o, intern(verb));
        if (!fn || !(fn->function_flags & kFuncExec)) continue;
        std::vector<Value> args;
        std::istringstream words(rest);
        for (Property* p : fn->properties) {
            if (!(p->flags & kParm) || (p->flags & kReturnParm)) continue;
            Value v;
            std::string word;
            if (p->kind == PropKind::String) std::getline(words >> std::ws, word);
            else words >> word;
            if (!word.empty()) rt_.import_text(*p, word, v);
            args.push_back(v);
        }
        rt_.call(o, fn, std::move(args));
        return;
    }
    exec(command);
}

void GameEngine::key_type(int key, const std::string& unicode) {
    if (dev_.key_type(key, unicode)) return;
    if (gui_.key_type(key, unicode)) return;
    if (!master_ || !viewport_) return;
    rt_.call(master_, "Process_KeyType",
             {rt_.prop(viewport_, "LocalInteractions"), Value::byte(static_cast<std::uint8_t>(key)), Value::string(unicode)});
}

void GameEngine::mouse_move(float x, float y) {
    dev_.mouse_move(x, y);
    gui_.mouse_move(x, y);
    if (viewport_) {
        rt_.prop(viewport_, "WindowsMouseX") = Value::flt(x);
        rt_.prop(viewport_, "WindowsMouseY") = Value::flt(y);
    }
}

std::string GameEngine::exec(std::string_view command) {
    auto [verb, rest] = split_word(command);
    if (iequals(verb, "get")) {
        auto [where, key] = split_word(rest);
        if (where.size() > 4 && iequals(where.substr(0, 4), "ini:")) {
            // ini:Section.Key names a class whose section holds the value
            // (ini:Engine.Engine.ViewportManager -> [WinDrv.WindowsClient]).
            const std::string ref = where.substr(4);
            const auto dot = ref.rfind('.');
            std::string section = ref;
            if (dot != std::string::npos)
                if (auto cls = rt_.config().get(ref.substr(0, dot), ref.substr(dot + 1))) section = *cls;
            return rt_.config().get(section, key).value_or("");
        }
        Class* cls = rt_.find_class(where);
        if (!cls) cls = rt_.find_class(std::string("Engine.") + where);
        if (cls && cls->defaults)
            if (Property* p = cls->find_property(intern(key)))
                return rt_.describe(cls->defaults->props[static_cast<std::size_t>(p->slot)]);
        return "";
    }
    // The controls page: key names by number, what a key is bound to, and
    // "set Input KEY COMMANDS" to bind it.
    if (iequals(verb, "keyname")) return key_name(std::atoi(rest.c_str()));
    if (iequals(verb, "keybinding")) return rt_.config("User").get("Engine.Input", trim(rest)).value_or("");
    if (iequals(verb, "set")) {
        auto [where, assignment] = split_word(rest);
        auto [key, value] = split_word(assignment);
        if (iequals(where, "input")) {
            rt_.set_setting("User", "Engine.Input", key, value);
            return "";
        }
        if (where.size() > 4 && iequals(where.substr(0, 4), "ini:")) {
            // As "get ini:" reads it (the options menu sets the sound volumes
            // this way); kept in memory for this run.
            const std::string ref = where.substr(4);
            const auto dot = ref.rfind('.');
            std::string section = ref;
            if (dot != std::string::npos)
                if (auto cls = rt_.config().get(ref.substr(0, dot), ref.substr(dot + 1))) section = *cls;
            rt_.set_setting("System", section, key, value);
            return "";
        }
        Class* cls = rt_.find_class(where);
        if (!cls) cls = rt_.find_class(std::string("Engine.") + where);
        if (cls && cls->defaults)
            if (Property* p = cls->find_property(intern(key))) {
                // As UE2's UObject::GlobalSetProperty: every object of the
                // class takes the value, then the class defaults. (The
                // Options menu's mouse speed and invert reach the player's
                // live PlayerInput this way.)
                const auto slot = static_cast<std::size_t>(p->slot);
                rt_.for_each_object(cls, [&](Object* o) {
                    if (o != cls->defaults && slot < o->props.size()) rt_.import_text(*p, value, o->props[slot]);
                });
                rt_.import_text(*p, value, cls->defaults->props[static_cast<std::size_t>(p->slot)]);
                if (world_) world_->colliders_changed();  // it may have switched collision on
                // A config variable is saved, as the original engine did
                // ("set PlayerInput MouseSensitivity 3" from the options).
                if (p->flags & kConfig) {
                    rt_.set_setting(iequals(name_text(cls->config_name), "User") ? "User" : "System",
                                    name_text(cls->package_name) + "." + name_text(cls->name), key, value);
                }
            }
        return "";
    }
    // The pause menu holds the level's sounds while it is open.
    if (iequals(verb, "pausesounds") || iequals(verb, "unpausesounds")) {
        sound_.pause_all(iequals(verb, "pausesounds"));
        return "";
    }
    // A testing aid: "enhanced" lists Lapifors' own options, "enhanced KEY
    // VALUE" sets one as its Options control would.
    if (iequals(verb, "enhanced")) {
        std::istringstream in{std::string(rest)};
        std::string key, value;
        in >> key >> value;
        if (!key.empty() && !enhanced_.set(key, value)) return "unknown option " + key;
        return enhanced_.describe();
    }
    // A testing aid: shows a dialogue line's caption as "All speech" would.
    if (iequals(verb, "caption")) {
        std::string text = rt_.localize("all", trim(rest), "HPdialog");
        if (text.starts_with("<?")) text = rt_.localize("all", trim(rest), "BumpDialog");  // the hint lines
        show_caption(trim(rest), text, 4.0f);
        return caption_;
    }
    if (iequals(verb, "togglefullscreen")) {
        fullscreen = !fullscreen;
        rt_.set_setting("System", "WinDrv.WindowsClient", "StartupFullscreen", fullscreen ? "True" : "False");
        if (on_set_resolution) on_set_resolution(0, 0, fullscreen);
        return "";
    }
    if (iequals(verb, "isfullscreen")) return fullscreen ? "1" : "0";
    // GUIPage.CheckResolution asks for the screen size as a console command.
    if (iequals(verb, "getcurrentres"))
        return std::to_string(static_cast<int>(gui_.res_x)) + "x" + std::to_string(static_cast<int>(gui_.res_y));
    // Every screen size the options menu offers can be shown: the game is
    // drawn at that size and scaled to the window.
    if (iequals(verb, "supportedresolution")) return "1";
    if (iequals(verb, "setres")) {
        int w = 0, h = 0, depth = 32;
        char mode = 0;
        const int n = std::sscanf(rest.c_str(), "%dx%dx%d%c", &w, &h, &depth, &mode);
        if (n < 2 || w < 320 || h < 240 || w > 8192 || h > 8192) return "0";
        // The game's options page always asks for full screen ("...x32f"):
        // the original ran only full screen and its menu has no windowed
        // switch. Lapifors starts in a window, so a new size keeps the
        // current mode; Alt+Enter (TOGGLEFULLSCREEN) changes the mode.
        // Only "w" from the console asks for a window explicitly.
        const bool full = n >= 4 && (mode == 'w' || mode == 'W') ? false : fullscreen;
        fullscreen = full;
        const char* prefix = full ? "Fullscreen" : "Windowed";
        rt_.set_setting("System", "WinDrv.WindowsClient", std::string(prefix) + "ViewportX", std::to_string(w));
        rt_.set_setting("System", "WinDrv.WindowsClient", std::string(prefix) + "ViewportY", std::to_string(h));
        rt_.set_setting("System", "WinDrv.WindowsClient", "StartupFullscreen", full ? "True" : "False");
        if (on_set_resolution) on_set_resolution(w, h, full);
        return "1";
    }
    // Picture settings from the options menu: kept, so that the menu shows
    // them again ("get ini:Engine.Engine.ViewportManager Gamma").
    if (iequals(verb, "gamma") || iequals(verb, "brightness") || iequals(verb, "contrast")) {
        std::string key = to_lower(verb);
        key[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(key[0])));
        const std::string section = rt_.config().get("Engine.Engine", "ViewportManager").value_or("WinDrv.WindowsClient");
        rt_.set_setting("System", section, key, trim(rest));
        return "";
    }
    // Saved games: "SaveGame N" saves to slot N after this tick; "CopySavedGame
    // A B" copies slot A's save to slot B; "LoadGame N" loads one.
    if (iequals(verb, "savegame")) {
        if (Object* controller = viewport_ ? rt_.prop(viewport_, "Actor").o : nullptr) {
            rt_.prop(controller, "iSaveSlotID") = Value::integer(std::atoi(rest.c_str()));
            rt_.prop(controller, "bQueuedToSaveGame") = Value::boolean(true);
        }
        return "";
    }
    if (iequals(verb, "copysavedgame")) {
        auto [from, to] = split_word(rest);
        // After any save still being written (the one just made, usually).
        if (!from.empty() && !to.empty() && !is_inside_lapifors_repo(rt_.save_dir))
            queue_save_file_work([a = rt_.save_file(std::atoi(from.c_str())), b = rt_.save_file(std::atoi(to.c_str()))] {
                std::error_code ec;
                std::filesystem::copy_file(a, b, std::filesystem::copy_options::overwrite_existing, ec);
                return ec ? "CopySavedGame: " + ec.message() : std::string();
            });
        return "";
    }
    if (iequals(verb, "loadgame")) {
        pending_travel_ = "?LOAD=" + rest;
        return "";
    }
    // "ServerTravel URL": a level change the way the game makes one, carrying
    // the player's inventory and persistent data along.
    if (iequals(verb, "servertravel")) {
        if (world_ && world_->level) rt_.call(world_->level, "ServerTravel", {Value::string(rest), Value::boolean(true)});
        return "";
    }
    if (iequals(verb, "open") || iequals(verb, "start") || iequals(verb, "travel")) {
        pending_travel_ = rest;
        return "";
    }
    if (iequals(verb, "exit") || iequals(verb, "quit")) {
        std::fprintf(stderr, "console: %s (quitting)\n", std::string(verb).c_str());
        quit_ = true;
        return "";
    }
    // Sound, rendering and debug switches: accepted; nothing to do yet.
    return "";
}

// ---- Natives ----

void register_engine_loop_natives(Runtime& rt) {
    using Args = std::vector<Value*>;
    auto reg = [&](const char* cls, const char* name, NativeFn fn) { rt.register_native(cls, name, std::move(fn)); };
    reg("Interaction", "ConsoleCommand", [&rt](Frame&, Object*, Args& a, Value& r) {
        // As UInteraction::execConsoleCommand: through the viewport's player,
        // so that the console reaches the player's exec functions.
        if (rt.player_command) rt.player_command(a[0]->s);
        else if (rt.console_command) rt.console_command(a[0]->s);
        r = Value::boolean(true);
    });
    reg("Interaction", "Initialize", [&rt](Frame&, Object* self, Args&, Value&) { rt.call(self, "Initialized", {}); });
    reg("Interaction", "WorldToScreen", [](Frame&, Object*, Args&, Value& r) { (void)r; });
    reg("Interaction", "ScreenToWorld", [](Frame&, Object*, Args&, Value& r) { (void)r; });
    reg("InteractionMaster", "Travel", [&rt](Frame&, Object*, Args& a, Value&) {
        if (rt.console_command) rt.console_command("open " + a[0]->s);
    });
}

// Songs are Ogg Vorbis files in the game's Music folder, named without
// regard to case or extension.
media::Mixer::Clip GameEngine::song_clip(const std::string& name) {
    std::string key = to_lower(trim(name));
    if (ends_with_icase(key, ".ogg")) key.resize(key.size() - 4);
    auto [it, fresh] = songs_.try_emplace(key);
    if (!fresh || key.empty()) return it->second;
    std::string error = "not found";
    std::error_code ec;
    for (const auto& dir : {maps_dir_.parent_path() / "Music", maps_dir_.parent_path() / "music"}) {
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            if (to_lower(path_to_utf8(e.path().filename())) != key + ".ogg") continue;
            std::ifstream in(e.path(), std::ios::binary);
            std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (auto clip = media::decode_ogg(bytes, error)) it->second = std::make_shared<media::AudioClip>(std::move(*clip));
            break;
        }
        if (!ec) break;
    }
    if (!it->second && rt_.log) rt_.log("music " + key + ": " + error);
    return it->second;
}

int GameEngine::play_music(const std::string& song, float fade_in, bool loop, bool stab) {
    const media::Mixer::Clip clip = song_clip(song);
    if (!clip) return 0;
    // A new song takes over from the one playing; a stab plays over it.
    if (!stab) {
        std::vector<int> songs;
        for (const auto& [h, m] : music_playing_)
            if (!m.stab) songs.push_back(h);
        for (int h : songs) stop_music(h, fade_in);
    }
    const int handle = next_music_handle_++;
    music_playing_[handle] = Song{stab, sound_.play_music(clip, fade_in, loop), song,
                                  loop ? -1.0f : static_cast<float>(clip->seconds())};
    if (!stab) {
        current_song_ = song;
        current_song_handle_ = handle;
    }
    if (on_music_play) on_music_play(handle, *clip, fade_in, loop);
    return handle;
}

void GameEngine::stop_music(int handle, float fade_out) {
    auto it = music_playing_.find(handle);
    if (it == music_playing_.end()) return;
    sound_.stop_music(it->second.voice, fade_out);
    music_playing_.erase(it);
    if (on_music_stop) on_music_stop(handle, fade_out);
}

media::Mixer::Clip GameEngine::sound_clip(Object* sound) {
    auto [it, fresh] = sounds_.try_emplace(sound);
    if (fresh && sound && sound->source) {
        std::string error;
        if (auto snd = unreal::read_sound(*sound->source.pkg, sound->source.ref, error)) {
            std::optional<media::AudioClip> clip;
            if (snd->file_type == "wav") clip = media::decode_wav(snd->data, error);
            else if (snd->file_type == "bik") clip = media::decode_bink_audio(snd->data, error);
            if (clip) it->second = std::make_shared<media::AudioClip>(std::move(*clip));
        }
        if (!it->second && rt_.log) rt_.log("sound " + name_text(sound->name) + ": " + error);
    }
    return it->second;
}

void GameEngine::play_movie_sound(PlayingMovie& m) {
    if (!m.movie || !m.movie->audio().channels) return;
    if (m.voice) mixer_.stop(m.voice);
    m.mixer = &mixer_;
    m.voice = sound_.play_flat(std::make_shared<media::AudioClip>(m.movie->audio()));
}

}  // namespace lapifors::vm
