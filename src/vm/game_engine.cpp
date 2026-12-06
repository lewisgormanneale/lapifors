#include "vm/game_engine.h"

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
    // Movies: decoding and display come later; until then a movie "plays" for a
    // moment and ends, so scripts waiting on it carry on.
    using Args = std::vector<Value*>;
    rt.register_native("Movie", "Play", [this](Frame&, Object* self, Args& a, Value&) {
        if (rt_.log) rt_.log("movie: " + a[0]->s + " (not shown yet)");
        rt_.prop(self, "FMovie") = Value::integer(1);
        movies_.emplace_back(self, rt_.time + 0.5);
    });
    rt.register_native("Movie", "IsPlaying", [this](Frame&, Object* self, Args&, Value& r) {
        r = Value::boolean(rt_.prop(self, "FMovie").i != 0);
    });
    rt.register_native("Movie", "IsPaused", [](Frame&, Object*, Args&, Value& r) { r = Value::boolean(false); });
    rt.register_native("Movie", "Pause", [](Frame&, Object*, Args&, Value&) {});
    auto stop = [this](Frame&, Object* self, Args&, Value&) { rt_.prop(self, "FMovie") = Value::integer(0); };
    rt.register_native("Movie", "StopNow", stop);
    rt.register_native("Movie", "StopAtEnd", stop);
    rt.register_native("Movie", "GetWidth", [](Frame&, Object*, Args&, Value& r) { r = Value::integer(640); });
    rt.register_native("Movie", "GetHeight", [](Frame&, Object*, Args&, Value& r) { r = Value::integer(480); });
}

GameEngine::~GameEngine() {
    rt_.console_command = nullptr;
    rt_.canvas = nullptr;
    rt_.gui = nullptr;
}

bool GameEngine::start(const std::filesystem::path& map, std::string& error) {
    maps_dir_ = map.parent_path();
    world_ = std::make_unique<World>(rt_);
    if (!world_->load_map(map, error)) return false;
    if (!viewport_) create_viewport();
    if (!login(error)) return false;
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

bool GameEngine::login(std::string& error) {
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
    player_ = rt_.call(game, fn, {Value::string(""), Value::string("?Name=Player"), Value::string("")}).o;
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
    if (!start(path, error) && rt_.log) rt_.log("travel to " + map + ": " + error);
}

void GameEngine::tick(float dt) {
    if (!pending_travel_.empty()) {
        const std::string url = std::move(pending_travel_);
        pending_travel_.clear();
        travel(url);
    }
    if (world_) world_->tick(dt);
    if (master_) {
        rt_.call(master_, "Process_Tick", {rt_.prop(master_, "GlobalInteractions"), Value::flt(dt)});
        if (viewport_) rt_.call(master_, "Process_Tick", {rt_.prop(viewport_, "LocalInteractions"), Value::flt(dt)});
    }
    gui_.tick(dt);
    for (std::size_t i = 0; i < movies_.size();) {
        auto [movie, until] = movies_[i];
        if (rt_.prop(movie, "FMovie").i == 0) {
            movies_.erase(movies_.begin() + static_cast<std::ptrdiff_t>(i));
        } else if (rt_.time >= until) {
            rt_.prop(movie, "FMovie") = Value::integer(0);
            movies_.erase(movies_.begin() + static_cast<std::ptrdiff_t>(i));
            rt_.call(movie, "MovieEnded", {});
        } else {
            ++i;
        }
    }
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
        if (Object* hud = rt_.prop(player_, "myHUD").o) rt_.call(hud, "PostRender", {canvas});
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
