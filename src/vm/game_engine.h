#pragma once

// What the original game engine did around the scripts: load a map, log the
// local player in, create the console and the menu controller, run each frame
// (tick, then draw the HUD, console and menus onto a canvas), route input and
// console commands, and travel to other maps.

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vm/canvas.h"
#include "vm/gui.h"
#include "vm/runtime.h"
#include "vm/world.h"

namespace lapifors::vm {

class GameEngine {
public:
    explicit GameEngine(Runtime& rt);
    ~GameEngine();
    GameEngine(const GameEngine&) = delete;
    GameEngine& operator=(const GameEngine&) = delete;

    // Loads a map (a path to a .unr file) and logs the player in.
    bool start(const std::filesystem::path& map, std::string& error);
    void tick(float dt);
    // Draws the frame's 2D layer (HUD, console, menus) into `out`.
    void draw(int width, int height, DrawList& out);

    void key_event(int key, int action, float delta = 0);
    void key_type(int key, const std::string& unicode);
    void mouse_move(float x, float y);

    // A console command from a script or the player; returns its reply.
    std::string exec(std::string_view command);

    World& world() { return *world_; }
    GuiSystem& gui() { return gui_; }
    Object* player() const { return player_; }
    bool quit_requested() const { return quit_; }
    bool fullscreen = false;

private:
    void create_viewport();
    bool login(std::string& error);
    void travel(const std::string& url);

    Runtime& rt_;
    std::unique_ptr<World> world_;
    CanvasSystem canvas_;
    GuiSystem gui_;
    std::filesystem::path maps_dir_;
    Object* viewport_ = nullptr;
    Object* master_ = nullptr;
    Object* console_ = nullptr;
    Object* canvas_object_ = nullptr;
    Object* player_ = nullptr;
    std::string pending_travel_;
    std::vector<std::pair<Object*, double>> movies_;  // playing, and when they end
    bool quit_ = false;
};

// Natives that need the engine: console commands, interactions, movies.
void register_engine_loop_natives(Runtime& rt);

}  // namespace lapifors::vm
