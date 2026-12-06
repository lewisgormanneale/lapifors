#include "vm/game_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

#include "platform/paths.h"
#include "platform/text.h"

namespace lapifors::vm {

namespace {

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

GameEngine::GameEngine(Runtime& rt) : rt_(rt), canvas_(rt), gui_(rt, canvas_) {
    rt.canvas = &canvas_;
    rt.console_command = [this](std::string_view c) { return exec(c); };
    // Movies are Bink files in the game's Movies folder, played through FFmpeg.
    using Args = std::vector<Value*>;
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
        if (on_movie_sound && pm->movie->audio().channels && (a.size() < 2 || a[1]->as_bool()))
            on_movie_sound(pm->movie->audio());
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
    rt_.canvas = nullptr;
    rt_.gui = nullptr;
}

bool GameEngine::start(const std::filesystem::path& map, std::string& error, const std::string& options) {
    maps_dir_ = map.parent_path();
    map_path_ = map;
    // The old level goes first: its movies, then its actors.
    movies_.clear();
    Object* world_info = world_ ? world_->world_info : nullptr;  // the game's state carries over
    world_.reset();
    world_ = std::make_unique<World>(rt_);
    world_->world_info = world_info;
    if (!world_->load_map(map, error, options)) return false;
    if (!viewport_) create_viewport();
    if (!login(error, options)) return false;
    if (gui_.controller) rt_.call(gui_.controller, "NotifyLevelChange", {});
    if (console_) rt_.call(console_, "NotifyLevelChange", {});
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

void GameEngine::travel(const std::string& url) {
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
    if (!start(path, error, q == std::string::npos ? std::string() : url.substr(q)) && rt_.log)
        rt_.log("travel to " + map + ": " + error);
}

void GameEngine::tick(float dt) {
    if (!pending_travel_.empty()) {
        const std::string url = std::move(pending_travel_);
        pending_travel_.clear();
        travel(url);
    }
    if (world_) world_->tick(dt);
    view_ = world_ ? compute_view() : View{};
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
    for (std::size_t i = 0; i < movies_.size();) {
        PlayingMovie& m = *movies_[i];
        bool ended = false;
        if (!m.paused && m.movie && !m.movie->advance(dt)) {
            if (m.loop && !m.stop_at_end && m.movie->rewind()) {
                if (on_movie_sound && m.movie->audio().channels) on_movie_sound(m.movie->audio());
            } else {
                ended = true;
            }
        }
        if (!ended) {
            ++i;
            continue;
        }
        Object* obj = m.object;
        movies_.erase(movies_.begin() + static_cast<std::ptrdiff_t>(i));
        rt_.prop(obj, "FMovie") = Value::integer(0);
        rt_.call(obj, "MovieEnded", {});
    }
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
        if (Object* hud = rt_.prop(player_, "myHUD").o) {
            rt_.call(hud, "PostRender", {canvas});
            draw_movie(hud, out);
        }
    }
    if (master_ && viewport_) {
        rt_.call(master_, "Process_PostRender", {rt_.prop(viewport_, "LocalInteractions"), canvas});
        rt_.call(master_, "Process_PostRender", {rt_.prop(master_, "GlobalInteractions"), canvas});
    }
    gui_.draw(canvas_object_);
    canvas_.end();
}

void GameEngine::key_event(int key, int action, float delta) {
    if (gui_.key_event(key, action, delta)) return;
    if (!master_ || !viewport_) return;
    Function* fn = rt_.find_function(master_, intern("Process_KeyEvent"));
    if (!fn) return;
    for (const char* list : {"LocalInteractions", "GlobalInteractions"}) {
        Object* holder = std::string_view(list) == "LocalInteractions" ? viewport_ : master_;
        if (rt_.call(master_, fn, {rt_.prop(holder, list), Value::byte(static_cast<std::uint8_t>(key)),
                                   Value::byte(static_cast<std::uint8_t>(action)), Value::flt(delta)})
                .as_bool())
            return;
    }
}

void GameEngine::key_type(int key, const std::string& unicode) {
    if (gui_.key_type(key, unicode)) return;
    if (!master_ || !viewport_) return;
    rt_.call(master_, "Process_KeyType",
             {rt_.prop(viewport_, "LocalInteractions"), Value::byte(static_cast<std::uint8_t>(key)), Value::string(unicode)});
}

void GameEngine::mouse_move(float x, float y) {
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
    if (iequals(verb, "set")) {
        auto [where, assignment] = split_word(rest);
        auto [key, value] = split_word(assignment);
        Class* cls = rt_.find_class(where);
        if (cls && cls->defaults)
            if (Property* p = cls->find_property(intern(key)))
                rt_.import_text(*p, value, cls->defaults->props[static_cast<std::size_t>(p->slot)]);
        return "";
    }
    if (iequals(verb, "isfullscreen")) return fullscreen ? "1" : "0";
    if (iequals(verb, "open") || iequals(verb, "start") || iequals(verb, "travel")) {
        pending_travel_ = rest;
        return "";
    }
    if (iequals(verb, "exit") || iequals(verb, "quit")) {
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
        if (rt.console_command) rt.console_command(a[0]->s);
        r = Value::boolean(true);
    });
    reg("Interaction", "Initialize", [&rt](Frame&, Object* self, Args&, Value&) { rt.call(self, "Initialized", {}); });
    reg("Interaction", "WorldToScreen", [](Frame&, Object*, Args&, Value& r) { (void)r; });
    reg("Interaction", "ScreenToWorld", [](Frame&, Object*, Args&, Value& r) { (void)r; });
    reg("InteractionMaster", "Travel", [&rt](Frame&, Object*, Args& a, Value&) {
        if (rt.console_command) rt.console_command("open " + a[0]->s);
    });
}

}  // namespace lapifors::vm
