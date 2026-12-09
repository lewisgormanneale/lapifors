#pragma once

// Lapifors' own developer tools (not part of the original game): a menu over
// the game, opened with F1 (or `) when the launcher's "Dev tools menu" is on
// (lapifors run --dev-tools). It jumps to any level, teleports, skips
// cutscenes, and switches testing aids (god mode, noclip, game speed,
// collision shapes, frame rate and position read-outs). The game is held
// still while it is open.

#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "vm/canvas.h"

namespace lapifors::vm {

class GameEngine;

class DevMenu {
public:
    explicit DevMenu(GameEngine& engine) : engine_(engine) {}

    bool enabled = false;
    bool is_open() const { return open_; }
    // Read by the app, which draws the shapes with the level.
    bool show_collision = false;

    // Input, before the game sees it; true when the menu used it.
    bool key_event(int key, int action, float delta);
    bool key_type(int key, const std::string& unicode);
    void mouse_move(float x, float y) { mouse_x_ = x, mouse_y_ = y; }
    // Before and after the world's tick: noclip, god mode, game speed.
    void before_world_tick(float dt);
    void after_world_tick();
    // Drawn over everything else (the menu, and the read-outs when on).
    void draw(CanvasSystem& canvas, Object* canvas_object, DrawList& out);
    // A new level started: anything kept about the last one goes.
    void level_changed();

    void open();
    void close();
    // Testing aid (lapifors vm): what the menu shows now, one row a line.
    std::string describe();

private:
    struct Item {
        std::string label, value;
        std::function<void()> activate;           // Enter, click
        std::function<void(int)> adjust;          // Left/Right: -1 / +1
        bool back = false;                        // the "< Back" row
    };
    enum class Page { Main, Levels, Teleport, Places, Give };
    std::vector<Item> items();
    void go(Page p);
    void back();
    void activate(int index);
    void adjust(int index, int dir);
    void clamp_selection(int count);

    // Actions.
    void travel_to(const std::string& map);
    void skip_cutscene();
    void teleport_to_view();
    bool place_pawn(const std::array<float, 3>& at);
    void teleport_to(Object* actor);
    void set_noclip(bool on);
    void set_god(bool on);
    void call_controller(const char* fn, std::vector<Value> args);

    Object* pawn();
    std::vector<Object*> heroes();
    float rt_max_health(Object* pawn);
    std::array<float, 3> pawn_location();
    std::vector<std::string> map_names();
    std::vector<std::pair<std::string, Object*>> places();

    GameEngine& engine_;
    bool open_ = false;
    Page page_ = Page::Main;
    std::vector<std::pair<Page, int>> history_;  // pages left behind, and their selection
    int selected_ = 0;
    int scroll_ = 0;
    int rows_visible_ = 12;
    std::string filter_;
    float mouse_x_ = 0, mouse_y_ = 0;
    // Row boxes as last drawn (for the mouse): y top, height, x0, x1.
    std::array<float, 4> list_box_{};
    float row_h_ = 12;
    std::set<int> held_;  // keys down now (noclip moves with them)

    // Switches.
    bool god_ = false, noclip_ = false, show_fps_ = false, show_position_ = false;
    float speed_ = 1;
    std::vector<Object*> god_pawns_;
    float god_check_ = 0;
    std::string message_;  // the last action's result, shown at the bottom
    std::string shown_message_;
    float message_time_ = 0;
    std::optional<std::array<float, 3>> saved_spot_;
    std::string saved_spot_map_;
    std::vector<std::pair<std::string, Object*>> places_;  // cached while on the page
    // Frame rate, as drawn (real time, not game time).
    std::chrono::steady_clock::time_point last_draw_{};
    float fps_ = 0;
    std::optional<float> game_dilation_;  // the level's TimeDilation before a speed change
    float last_mouse_x_ = -1, last_mouse_y_ = -1;
};

}  // namespace lapifors::vm
