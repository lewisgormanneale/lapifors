#include "vm/dev_menu.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include "platform/paths.h"
#include "platform/text.h"
#include "vm/game_engine.h"
#include "vm/world.h"

namespace lapifors::vm {

namespace {

// Unreal key codes (EInputKey).
constexpr int kDevBackspace = 0x08, kDevEnter = 0x0D, kDevShift = 0x10, kDevCtrl = 0x11, kDevEscape = 0x1B,
              kDevSpace = 0x20, kDevPageUp = 0x21, kDevPageDown = 0x22, kDevEnd = 0x23, kDevHome = 0x24,
              kDevLeft = 0x25, kDevUp = 0x26, kDevRight = 0x27, kDevDown = 0x28, kDevF1 = 0x70, kDevTilde = 0xC0,
              kDevLeftMouse = 0x01, kDevRightMouse = 0x02, kDevWheelUp = 0xEC, kDevWheelDown = 0xED;
constexpr int kPress = 1, kRelease = 3, kAxis = 4;
constexpr int kPhysNone = 0, kPhysFalling = 2;

constexpr Rgba kPanel{12, 14, 40, 225}, kRowHot{70, 62, 22, 235}, kGold{245, 205, 110, 255}, kText{235, 235, 245, 255},
               kMuted{160, 165, 195, 255}, kOn{140, 235, 150, 255}, kOff{200, 120, 120, 255};

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool matches(const std::string& text, const std::string& filter) {
    return filter.empty() || lower(text).find(lower(filter)) != std::string::npos;
}

std::string on_off(bool b) { return b ? "on" : "off"; }

std::string speed_text(float s) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%gx", static_cast<double>(s));
    return buf;
}

constexpr float kSpeeds[] = {0.1f, 0.25f, 0.5f, 1, 2, 4};

}  // namespace

// ---- State ----

Object* DevMenu::pawn() {
    Object* pc = engine_.player_;
    return pc ? engine_.rt_.prop(pc, "Pawn").o : nullptr;
}

std::array<float, 3> DevMenu::pawn_location() {
    std::array<float, 3> at{};
    if (Object* p = pawn()) {
        const Value& l = engine_.rt_.prop(p, "Location");
        for (std::size_t i = 0; i < 3 && i < l.elems.size(); ++i) at[i] = l.elems[i].as_float();
    }
    return at;
}

std::vector<std::string> DevMenu::map_names() {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(engine_.maps_dir_, ec)) {
        const std::string file = path_to_utf8(e.path().filename());
        if (lower(path_to_utf8(e.path().extension())) != ".unr") continue;
        names.push_back(file.substr(0, file.size() - 4));
    }
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) { return lower(a) < lower(b); });
    return names;
}

// Places to teleport to: where the level starts the player, its triggers,
// and its characters.
std::vector<std::pair<std::string, Object*>> DevMenu::places() {
    std::vector<std::pair<std::string, Object*>> out;
    if (!engine_.world_) return out;
    Runtime& rt = engine_.rt_;
    Class* start = rt.find_class("Engine.PlayerStart");
    Class* triggers = rt.find_class("Engine.Triggers");
    Class* pawn_class = rt.find_class("Engine.Pawn");
    Object* me = pawn();
    std::vector<std::pair<std::string, Object*>> starts, trigs, pawns;
    for (Object* a : engine_.world_->actors) {
        if (!a || a == me || rt.prop(a, "bDeleteMe").as_bool()) continue;
        std::string label = name_text(a->name);
        auto with = [&](const char* what, const char* prop) {
            const Value& v = rt.prop(a, prop);
            if (v.type == ValueType::Name && v.i && name_text(static_cast<NameId>(v.i)) != "None" &&
                name_text(static_cast<NameId>(v.i)) != name_text(a->cls->name))
                label += std::string("  ") + what + " " + name_text(static_cast<NameId>(v.i));
        };
        if (start && a->is_a(start)) {
            starts.emplace_back("Start: " + label, a);
        } else if (triggers && a->is_a(triggers)) {
            with("tag", "Tag");
            with("event", "Event");
            trigs.emplace_back("Trigger: " + label, a);
        } else if (pawn_class && a->is_a(pawn_class)) {
            pawns.emplace_back("Character: " + label, a);
        }
    }
    auto by_name = [](const auto& x, const auto& y) { return lower(x.first) < lower(y.first); };
    for (auto* group : {&starts, &pawns, &trigs}) {
        std::sort(group->begin(), group->end(), by_name);
        out.insert(out.end(), group->begin(), group->end());
    }
    return out;
}

// ---- Pages ----

std::vector<DevMenu::Item> DevMenu::items() {
    std::vector<Item> list;
    Runtime& rt = engine_.rt_;
    auto row = [&](std::string label, std::string value, std::function<void()> act, std::function<void(int)> adj = {}) {
        list.push_back({std::move(label), std::move(value), std::move(act), std::move(adj)});
    };
    if (page_ != Page::Main) list.push_back({"< Back", "", [this] { back(); }, {}, true});
    switch (page_) {
        case Page::Main: {
            row("Go to level...", "", [this] { go(Page::Levels); });
            row("Teleport...", "", [this] { go(Page::Teleport); });
            row("Skip cutscene", "", [this] { skip_cutscene(); });
            row("Restart level", "", [this] {
                travel_to(path_to_utf8(engine_.map_path_.stem()));
            });
            row("God mode", on_off(god_), [this] { set_god(!god_); }, [this](int) { set_god(!god_); });
            row("Noclip (WASD, Space up, Ctrl down)", on_off(noclip_), [this] { set_noclip(!noclip_); },
                [this](int) { set_noclip(!noclip_); });
            {
                auto step = [this](int dir) {
                    int i = 0;
                    while (i < 5 && kSpeeds[i] < speed_ - 0.001f) ++i;
                    i = std::clamp(i + dir, 0, 5);
                    speed_ = kSpeeds[i];
                };
                row("Game speed", speed_text(speed_), [step] { step(+1); }, step);
            }
            row("Show collision shapes", on_off(show_collision), [this] { show_collision = !show_collision; },
                [this](int) { show_collision = !show_collision; });
            row("Show frame rate", on_off(show_fps_), [this] { show_fps_ = !show_fps_; },
                [this](int) { show_fps_ = !show_fps_; });
            row("Show position", on_off(show_position_), [this] { show_position_ = !show_position_; },
                [this](int) { show_position_ = !show_position_; });
            row("Give items...", "", [this] { go(Page::Give); });
            row("Close", "F1", [this] { close(); });
            break;
        }
        case Page::Levels: {
            const std::string current = lower(path_to_utf8(engine_.map_path_.stem()));
            for (const std::string& m : map_names())
                if (matches(m, filter_)) row(m, lower(m) == current ? "here" : "", [this, m] { travel_to(m); });
            break;
        }
        case Page::Teleport: {
            row("To where you are looking", "", [this] { teleport_to_view(); });
            row("Remember this spot", "", [this] {
                if (!pawn()) return;
                saved_spot_ = pawn_location();
                saved_spot_map_ = engine_.world_ ? engine_.world_->map_name : "";
                char buf[96];
                std::snprintf(buf, sizeof buf, "Remembered (%.0f, %.0f, %.0f)", (*saved_spot_)[0], (*saved_spot_)[1], (*saved_spot_)[2]);
                message_ = buf;
            });
            {
                const bool have = saved_spot_ && engine_.world_ && saved_spot_map_ == engine_.world_->map_name;
                row("Back to remembered spot", have ? "" : "none", [this, have] {
                    if (!have) {
                        message_ = "No spot remembered on this level";
                        return;
                    }
                    message_ = place_pawn(*saved_spot_) ? "Teleported" : "That spot is blocked";
                });
            }
            row("To a start, character or trigger...", "", [this] { go(Page::Places); });
            break;
        }
        case Page::Places: {
            for (const auto& [label, actor] : places_) {
                if (!matches(label, filter_)) continue;
                Object* a = actor;
                std::string where;
                const Value& l = rt.prop(a, "Location");
                if (l.elems.size() >= 3) {
                    char buf[48];
                    std::snprintf(buf, sizeof buf, "%.0f %.0f %.0f", static_cast<double>(l.elems[0].as_float()),
                                  static_cast<double>(l.elems[1].as_float()), static_cast<double>(l.elems[2].as_float()));
                    where = buf;
                }
                row(label, where, [this, a] { teleport_to(a); });
            }
            break;
        }
        case Page::Give: {
            row("Full health", "", [this] {
                if (Object* p = pawn()) {
                    const float max = rt_max_health(p);
                    engine_.rt_.prop(p, "Health") = Value::flt(max);
                    message_ = "Health " + std::to_string(static_cast<int>(max));
                }
            });
            row("100 Bertie Bott's beans", "", [this] { call_controller("GiveBeans", {Value::integer(100)}); });
            row("All wizard cards, shields, portraits", "", [this] { call_controller("GiveAll", {}); });
            row("Marauder's Map", "", [this] { call_controller("GiveMap", {}); });
            break;
        }
    }
    return list;
}

float DevMenu::rt_max_health(Object* p) {
    const Value& m = engine_.rt_.prop(p, "MaxHealth");
    return m.as_float() > 0 ? m.as_float() : 100.0f;
}

void DevMenu::go(Page p) {
    history_.emplace_back(page_, selected_);
    page_ = p;
    selected_ = p == Page::Main ? 0 : 1;
    scroll_ = 0;
    filter_.clear();
    if (p == Page::Places) places_ = places();
    if (p == Page::Levels) {
        // Start on the level being played.
        const std::string current = lower(path_to_utf8(engine_.map_path_.stem()));
        const auto names = map_names();
        for (std::size_t i = 0; i < names.size(); ++i)
            if (lower(names[i]) == current) selected_ = static_cast<int>(i) + 1;
        scroll_ = std::max(0, selected_ - rows_visible_ / 2);
    }
}

void DevMenu::back() {
    if (history_.empty()) {
        close();
        return;
    }
    page_ = history_.back().first;
    selected_ = history_.back().second;
    history_.pop_back();
    scroll_ = std::max(0, selected_ - rows_visible_ / 2);
    filter_.clear();
}

void DevMenu::open() {
    if (!enabled) return;
    open_ = true;
    page_ = Page::Main;
    history_.clear();
    selected_ = 0;
    scroll_ = 0;
    filter_.clear();
}

void DevMenu::close() { open_ = false; }

void DevMenu::clamp_selection(int count) {
    selected_ = std::clamp(selected_, 0, std::max(0, count - 1));
    if (selected_ < scroll_) scroll_ = selected_;
    if (selected_ >= scroll_ + rows_visible_) scroll_ = selected_ - rows_visible_ + 1;
    scroll_ = std::clamp(scroll_, 0, std::max(0, count - rows_visible_));
}

void DevMenu::activate(int index) {
    auto list = items();
    if (index < 0 || index >= static_cast<int>(list.size())) return;
    if (list[static_cast<std::size_t>(index)].activate) list[static_cast<std::size_t>(index)].activate();
}

void DevMenu::adjust(int index, int dir) {
    auto list = items();
    if (index < 0 || index >= static_cast<int>(list.size())) return;
    if (list[static_cast<std::size_t>(index)].adjust) list[static_cast<std::size_t>(index)].adjust(dir);
    else if (dir < 0) back();
}

// ---- Input ----

bool DevMenu::key_event(int key, int action, float) {
    if (!enabled) return false;
    if (action == kPress) held_.insert(key);
    if (action == kRelease) held_.erase(key);
    if (action == kPress && (key == kDevF1 || key == kDevTilde)) {
        if (open_) close();
        else open();
        return true;
    }
    if (!open_) return false;
    // Releases reach the game (it forgets keys held when the menu opened);
    // everything else stays here while the menu is open.
    if (action == kRelease) return false;
    if (action != kPress) return true;
    const int count = static_cast<int>(items().size());
    switch (key) {
        case kDevUp: --selected_; break;
        case kDevDown: ++selected_; break;
        case kDevPageUp: selected_ -= rows_visible_; break;
        case kDevPageDown: selected_ += rows_visible_; break;
        case kDevHome: selected_ = 0; break;
        case kDevEnd: selected_ = count - 1; break;
        case kDevEnter: activate(selected_); break;
        case kDevRight: adjust(selected_, +1); break;
        case kDevLeft: adjust(selected_, -1); break;
        case kDevEscape: back(); break;
        case kDevBackspace:
            if (!filter_.empty()) filter_.pop_back(), selected_ = 1, scroll_ = 0;
            else back();
            break;
        case kDevWheelUp: scroll_ = std::max(0, scroll_ - 3); return true;
        case kDevWheelDown: scroll_ = std::min(std::max(0, count - rows_visible_), scroll_ + 3); return true;
        case kDevRightMouse: back(); break;
        case kDevLeftMouse: {
            const auto [top, h, x0, x1] = list_box_;
            if (mouse_x_ >= x0 && mouse_x_ < x1 && mouse_y_ >= top && mouse_y_ < top + h && row_h_ > 0) {
                const int row = scroll_ + static_cast<int>((mouse_y_ - top) / row_h_);
                if (row < count) {
                    selected_ = row;
                    activate(row);
                }
            }
            break;
        }
        default: break;
    }
    if (open_) clamp_selection(static_cast<int>(items().size()));
    return true;
}

bool DevMenu::key_type(int, const std::string& unicode) {
    if (!enabled || !open_) return false;
    // The keys that open and close the menu type nothing.
    if (unicode == "`" || unicode == "~") return true;
    // Lists filter as you type.
    if ((page_ == Page::Levels || page_ == Page::Places) && unicode.size() == 1 &&
        std::isprint(static_cast<unsigned char>(unicode[0])) && unicode[0] != ' ') {
        filter_ += unicode;
        selected_ = 1;
        scroll_ = 0;
        clamp_selection(static_cast<int>(items().size()));
    }
    return true;
}

// ---- Actions ----

void DevMenu::call_controller(const char* fn, std::vector<Value> args) {
    Object* pc = engine_.player_;
    if (!pc || !engine_.rt_.find_function(pc, intern(fn))) {
        message_ = std::string("This level's player has no ") + fn;
        return;
    }
    engine_.rt_.call(pc, fn, std::move(args));
    message_ = "Done";
}

void DevMenu::travel_to(const std::string& map) {
    engine_.pending_travel_ = map;
    message_ = "Loading " + map;
    close();
}

// As the game's skip key, for any cutscene (also those marked unskippable).
void DevMenu::skip_cutscene() {
    Runtime& rt = engine_.rt_;
    if (engine_.world_)
        if (Class* cut = rt.find_class("KWGame.KWCutScene"))
            for (Object* a : engine_.world_->actors)
                if (a && a->is_a(cut)) rt.prop(a, "bNoBypass") = Value::boolean(false);
    engine_.exec_player_command("BypassCutscene");
    message_ = "Skipped";
    close();
}

// Puts the player's pawn at a place, nudged out of walls as the game's
// SetLocation does; tries a little higher when the spot is blocked.
bool DevMenu::place_pawn(const std::array<float, 3>& at) {
    Object* p = pawn();
    if (!p) return false;
    Runtime& rt = engine_.rt_;
    Value loc = rt.prop(p, "Location");
    if (loc.elems.size() < 3) return false;
    for (float up : {0.0f, 40.0f, 100.0f, 200.0f}) {
        for (std::size_t i = 0; i < 3; ++i) loc.elems[i] = Value::flt(at[i] + (i == 2 ? up : 0));
        if (rt.call(p, "SetLocation", {loc}).as_bool()) {
            Value& vel = rt.prop(p, "Velocity");
            for (Value& c : vel.elems) c = Value::flt(0);
            if (!noclip_) rt.prop(p, "Physics") = Value::byte(kPhysFalling);
            return true;
        }
    }
    return false;
}

void DevMenu::teleport_to(Object* actor) {
    Runtime& rt = engine_.rt_;
    const Value& l = rt.prop(actor, "Location");
    if (l.elems.size() < 3) return;
    std::array<float, 3> at{l.elems[0].as_float(), l.elems[1].as_float(), l.elems[2].as_float()};
    // Beside a character rather than inside it.
    Class* pawn_class = rt.find_class("Engine.Pawn");
    bool ok = false;
    if (pawn_class && actor->is_a(pawn_class)) {
        const float r = rt.prop(actor, "CollisionRadius").as_float() + (pawn() ? rt.prop(pawn(), "CollisionRadius").as_float() : 30) + 16;
        for (const auto& [dx, dy] : std::array<std::pair<float, float>, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}})
            if ((ok = place_pawn({at[0] + dx * r, at[1] + dy * r, at[2]}))) break;
    } else {
        ok = place_pawn(at);
    }
    message_ = ok ? "Teleported to " + name_text(actor->name) : "Could not fit there";
    if (ok) close();
}

void DevMenu::teleport_to_view() {
    const GameEngine::View v = engine_.view_;
    if (!v.valid || !engine_.world_ || !pawn()) {
        message_ = "No view to look along";
        return;
    }
    const float cp = std::cos(v.rotation[0]), sp = std::sin(v.rotation[0]);
    const float cy = std::cos(v.rotation[1]), sy = std::sin(v.rotation[1]);
    const unreal::Vec3 dir{cp * cy, cp * sy, sp};
    const unreal::Vec3 start = v.location;
    const unreal::Vec3 end{start[0] + dir[0] * 20000, start[1] + dir[1] * 20000, start[2] + dir[2] * 20000};
    auto hit = engine_.world_->trace(start, end);
    if (!hit) {
        message_ = "Nothing there";
        return;
    }
    const float r = engine_.rt_.prop(pawn(), "CollisionRadius").as_float();
    const float h = engine_.rt_.prop(pawn(), "CollisionHeight").as_float();
    // Back off the surface by the pawn's size; stand on floors.
    std::array<float, 3> at{hit->location[0] + hit->normal[0] * (r + 4), hit->location[1] + hit->normal[1] * (r + 4),
                            hit->location[2] + hit->normal[2] * (r + 4)};
    if (hit->normal[2] > 0.7f) at[2] = hit->location[2] + h + 4;
    message_ = place_pawn(at) ? "Teleported" : "Could not fit there";
    close();
}

// The player's pawn, and the game's other hero pawns (KW games' player
// characters: Ron and Hermione in Prisoner of Azkaban).
std::vector<Object*> DevMenu::heroes() {
    std::vector<Object*> out;
    Object* me = pawn();
    if (me) out.push_back(me);
    if (!engine_.world_) return out;
    Class* hero = engine_.rt_.find_class("HGame.HPHeroPawn");
    if (!hero) return out;
    for (Object* a : engine_.world_->actors)
        if (a && a != me && a->is_a(hero) && !engine_.rt_.prop(a, "bDeleteMe").as_bool()) out.push_back(a);
    return out;
}

void DevMenu::set_god(bool on) {
    god_ = on;
    message_ = on ? "God mode on" : "God mode off";
    god_pawns_.clear();
    if (!on) {
        for (Object* h : heroes())
            if (h->cls->find_property(intern("bTakesDamageCheat"))) engine_.rt_.prop(h, "bTakesDamageCheat") = Value::boolean(true);
        if (engine_.player_) engine_.rt_.prop(engine_.player_, "bGodMode") = Value::boolean(false);
    }
}

void DevMenu::set_noclip(bool on) {
    if (noclip_ == on) return;
    noclip_ = on;
    message_ = on ? "Noclip on" : "Noclip off";
    if (!on)
        if (Object* p = pawn()) {
            engine_.rt_.prop(p, "bCollideWorld") = Value::boolean(true);
            engine_.rt_.prop(p, "Physics") = Value::byte(kPhysFalling);
        }
}

void DevMenu::level_changed() {
    places_.clear();
    god_pawns_.clear();
    game_dilation_.reset();
    if (page_ == Page::Places) back();
}

// ---- Ticking ----

void DevMenu::before_world_tick(float dt) {
    if (!enabled) return;
    // A message shows for a few seconds.
    if (message_ != shown_message_) shown_message_ = message_, message_time_ = 0;
    else if (!message_.empty() && (message_time_ += dt) > 4) message_.clear(), shown_message_.clear();
    Runtime& rt = engine_.rt_;
    if (engine_.world_ && engine_.world_->level) {
        // A multiple of the level's own TimeDilation, which comes back at 1x.
        Value& td = rt.prop(engine_.world_->level, "TimeDilation");
        if (speed_ != 1) {
            if (!game_dilation_) game_dilation_ = td.as_float();
            td = Value::flt(*game_dilation_ * speed_);
        } else if (game_dilation_) {
            td = Value::flt(*game_dilation_);
            game_dilation_.reset();
        }
    }
    Object* p = pawn();
    if (!p) return;
    if (god_) {
        // The game's own switch (KWPawn.bTakesDamageCheat, its FraserIsGod
        // command) and the engine's (Controller.bGodMode), for the player
        // and the friends whose death also ends the level (Ron, Hermione).
        if ((god_check_ -= dt) <= 0 || god_pawns_.empty()) {
            god_check_ = 1;
            god_pawns_ = heroes();
        }
        for (Object* h : god_pawns_)
            if (h->cls->find_property(intern("bTakesDamageCheat"))) rt.prop(h, "bTakesDamageCheat") = Value::boolean(false);
        if (engine_.player_) rt.prop(engine_.player_, "bGodMode") = Value::boolean(true);
    }
    if (noclip_) {
        rt.prop(p, "bCollideWorld") = Value::boolean(false);
        rt.prop(p, "Physics") = Value::byte(kPhysNone);
        Value& vel = rt.prop(p, "Velocity");
        for (Value& c : vel.elems) c = Value::flt(0);
        if (open_) return;
        const GameEngine::View v = engine_.view_;
        const float yaw = v.valid ? v.rotation[1] : 0, pitch = v.valid ? v.rotation[0] : 0;
        const unreal::Vec3 fwd{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
        const unreal::Vec3 right{-std::sin(yaw), std::cos(yaw), 0};
        float f = 0, s = 0, u = 0;
        if (held_.count('W')) f += 1;
        if (held_.count('S')) f -= 1;
        if (held_.count('D')) s += 1;
        if (held_.count('A')) s -= 1;
        if (held_.count(kDevSpace)) u += 1;
        if (held_.count(kDevCtrl) || held_.count('C')) u -= 1;
        if (f == 0 && s == 0 && u == 0) return;
        // Real seconds, so that game speed doesn't slow the flying.
        const float speed = (held_.count(kDevShift) ? 2000.0f : 600.0f) * dt;
        Value loc = rt.prop(p, "Location");
        if (loc.elems.size() < 3) return;
        for (std::size_t i = 0; i < 3; ++i)
            loc.elems[i] = Value::flt(loc.elems[i].as_float() + (fwd[i] * f + right[i] * s + (i == 2 ? u : 0)) * speed);
        rt.call(p, "SetLocation", {loc});
    }
}

void DevMenu::after_world_tick() {
    if (!enabled || !noclip_) return;
    if (Object* p = pawn()) {
        engine_.rt_.prop(p, "Physics") = Value::byte(kPhysNone);
        Value& vel = engine_.rt_.prop(p, "Velocity");
        for (Value& c : vel.elems) c = Value::flt(0);
    }
}

// ---- Drawing ----

void DevMenu::draw(CanvasSystem& canvas, Object* canvas_object, DrawList& out) {
    if (!enabled) return;
    const auto now = std::chrono::steady_clock::now();
    if (last_draw_.time_since_epoch().count()) {
        const float dt = std::chrono::duration<float>(now - last_draw_).count();
        if (dt > 0) fps_ = fps_ <= 0 ? 1 / dt : fps_ * 0.9f + (1 / dt) * 0.1f;
    }
    last_draw_ = now;
    if (!canvas_object) return;
    Runtime& rt = engine_.rt_;
    // The game's own small HUD font (KWHud), else the HUD's or canvas's.
    Object* font = nullptr;
    if (Object* hud = engine_.player_ ? rt.prop(engine_.player_, "myHUD").o : nullptr) {
        for (const char* name : {"KWSmallFont", "SmallFont"})
            if (!font && hud->cls->find_property(intern(name))) font = rt.prop(hud, name).o;
    }
    if (!font) font = rt.prop(canvas_object, "SmallFont").o;
    if (!font) font = rt.prop(canvas_object, "Font").o;
    if (std::getenv("LAPIFORS_DEV_LOG")) std::fprintf(stderr, "dev: font %s\n", rt.describe(Value::object(font)).c_str());
    if (!font) return;
    const float W = static_cast<float>(out.width), H = static_cast<float>(out.height);
    const float line = std::max(8.0f, canvas.measure(font, "Ag")[1]);
    auto fill = [&](float x, float y, float w, float h, Rgba c) {
        DrawItem it;
        it.x = x, it.y = y, it.w = w, it.h = h;
        it.color = {c.r, c.g, c.b, c.a};
        it.style = kStyleAlpha;
        out.items.push_back(it);
    };
    auto text = [&](const std::string& s, float x, float y, Rgba c, float clip_x1 = 1e9f) {
        canvas.draw_text(font, s, x, y, c, kStyleAlpha, -1e9f, clip_x1);
        return canvas.measure(font, s)[0];
    };

    // Read-outs, top right.
    {
        std::vector<std::string> lines;
        if (show_fps_) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%.0f fps", static_cast<double>(fps_));
            lines.push_back(buf);
        }
        if (show_position_ && engine_.world_) {
            lines.push_back(engine_.world_->map_name);
            if (Object* p = pawn()) {
                const auto at = pawn_location();
                const Value& rot = rt.prop(p, "Rotation");
                const int yaw = rot.elems.size() >= 2 ? (rot.elems[1].as_int() & 0xFFFF) * 360 / 65536 : 0;
                char buf[96];
                std::snprintf(buf, sizeof buf, "%.0f, %.0f, %.0f  yaw %d", static_cast<double>(at[0]), static_cast<double>(at[1]),
                              static_cast<double>(at[2]), yaw);
                lines.push_back(buf);
                if (engine_.player_ && engine_.player_->state) lines.push_back(name_text(engine_.player_->state->name));
            }
        }
        if (god_) lines.push_back("god mode");
        if (noclip_) lines.push_back("noclip");
        if (speed_ != 1) lines.push_back("speed " + speed_text(speed_));
        float y = 4;
        for (const std::string& s : lines) {
            const float w = canvas.measure(font, s)[0];
            fill(W - w - 10, y - 1, w + 6, line + 2, {0, 0, 0, 150});
            text(s, W - w - 7, y, kText);
            y += line + 2;
        }
        if (!open_ && !message_.empty()) {
            const float w = canvas.measure(font, message_)[0];
            fill(6, H - line - 10, w + 8, line + 4, {0, 0, 0, 170});
            text(message_, 10, H - line - 8, kGold);
        }
    }
    if (!open_) return;

    // The menu: a panel on the left.
    const float pad = std::round(line * 0.5f);
    const float px = 8, py = 8, pw = std::min(W - 16, std::max(300.0f, W * 0.55f)), ph = H - 16;
    fill(px, py, pw, ph, kPanel);
    fill(px, py, pw, 1, kGold);
    float y = py + pad;
    std::string title = "LAPIFORS DEV TOOLS";
    if (page_ == Page::Levels) title += "  >  LEVELS";
    else if (page_ == Page::Teleport) title += "  >  TELEPORT";
    else if (page_ == Page::Places) title += "  >  TELEPORT TO";
    else if (page_ == Page::Give) title += "  >  GIVE";
    text(title, px + pad, y, kGold);
    y += line + pad;
    if (page_ == Page::Levels || page_ == Page::Places) {
        text(filter_.empty() ? "Type to filter" : "Filter: " + filter_ + "_", px + pad, y, filter_.empty() ? kMuted : kText);
        y += line + pad;
    }
    row_h_ = line + 4;
    const float footer = line + pad * 2 + (message_.empty() ? 0 : line + 2);
    rows_visible_ = std::max(3, static_cast<int>((py + ph - footer - y) / row_h_));
    const auto list = items();
    clamp_selection(static_cast<int>(list.size()));
    list_box_ = {y, static_cast<float>(rows_visible_) * row_h_, px, px + pw};
    // The row under the pointer is highlighted as it moves.
    if ((mouse_x_ != last_mouse_x_ || mouse_y_ != last_mouse_y_) && mouse_x_ >= px && mouse_x_ < px + pw && mouse_y_ >= y &&
        mouse_y_ < y + list_box_[1]) {
        const int r = scroll_ + static_cast<int>((mouse_y_ - y) / row_h_);
        if (r < static_cast<int>(list.size())) selected_ = r;
    }
    last_mouse_x_ = mouse_x_, last_mouse_y_ = mouse_y_;
    for (int i = scroll_; i < static_cast<int>(list.size()) && i < scroll_ + rows_visible_; ++i) {
        const Item& it = list[static_cast<std::size_t>(i)];
        const bool hot = i == selected_;
        if (hot) fill(px + 2, y, pw - 4, row_h_, kRowHot);
        float vw = 0;
        if (!it.value.empty()) {
            vw = canvas.measure(font, it.value)[0];
            const Rgba c = it.value == "on" ? kOn : it.value == "off" ? kOff : kMuted;
            text(it.value, px + pw - pad - vw, y + 2, c);
        }
        text(it.label, px + pad, y + 2, it.back ? kMuted : hot ? kGold : kText, px + pw - pad - vw - 8);
        y += row_h_;
    }
    if (list.size() > static_cast<std::size_t>(rows_visible_)) {
        // A scroll bar.
        const float track = list_box_[1];
        const float th = std::max(8.0f, track * static_cast<float>(rows_visible_) / static_cast<float>(list.size()));
        const float ty = list_box_[0] + (track - th) * static_cast<float>(scroll_) /
                                            static_cast<float>(std::max<std::size_t>(1, list.size() - static_cast<std::size_t>(rows_visible_)));
        fill(px + pw - 4, ty, 2, th, kGold);
    }
    float fy = py + ph - line - pad;
    text("Enter: choose   Esc: back   F1: close", px + pad, fy, kMuted, px + pw - pad);
    if (!message_.empty()) text(message_, px + pad, fy - line - 2, kGold, px + pw - pad);
    // The pointer.
    fill(mouse_x_, mouse_y_, 2, 9, kText);
    fill(mouse_x_, mouse_y_, 6, 2, kText);
}

std::string DevMenu::describe() {
    std::string s;
    const auto list = items();
    for (std::size_t i = 0; i < list.size(); ++i)
        s += std::string(static_cast<int>(i) == selected_ ? "> " : "  ") + list[i].label +
             (list[i].value.empty() ? "" : "  [" + list[i].value + "]") + "\n";
    return s;
}

}  // namespace lapifors::vm
