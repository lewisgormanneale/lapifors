#pragma once

// Lapifors' own options (not in the original game), shown in the game's
// Options pages in the grid places the original leaves empty, drawn with the
// game's own controls. Every option defaults to the original's behaviour.
// They are kept in LapiforsUser.ini, section [Lapifors.Enhanced].

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "vm/runtime.h"

namespace lapifors::vm {

struct EnhancedSettings {
    int frame_rate_limit = 60;  // frames a second drawn (0: no limit); the logic always ticks 60 a second
    bool vsync = true;
    float fov = 90;             // field of view outside cutscenes, degrees at 4:3 (90: the game's own)
    int anisotropy = 1;         // 1 (the original's LevelOfAnisotropy), 2, 4, 8, 16
    int msaa = 1;               // samples per pixel: 1 (off, the original), 2, 4, 8 (the renderer takes the most the GPU offers)
    int voice_volume = 100;     // speech, as a percentage of the game's Effects Volume (100: as the original)
    bool subtitles_all = false; // captions for the lines the game leaves without subtitles
    bool quick_save = false;    // F5 saves anywhere, F8 loads it (the original saves only at save books)
    bool controller = false;    // a game controller acts as the keys and mouse the game binds (the original had none)
    int spell_cursor = 0;       // 0: original colours; 1: blue over a target (for red-green colour blindness)
    int serial = 0;             // counts changes, so the app can see one
};

class EnhancedOptions {
public:
    explicit EnhancedOptions(Runtime& rt);
    EnhancedSettings settings;

    // True while a controller is in use (Enable Joystick on and one
    // connected): the game's hints then name its buttons (set by the app).
    bool controller_prompts = false;
    // Rewrites a hint's keyboard and mouse controls as controller buttons.
    static void controller_text(std::string& text);

    // Called after the player changes an option (by its key).
    std::function<void(const std::string& key)> on_change;

    // A testing aid: set an option by its key ("FrameRateLimit 120").
    bool set(const std::string& key, const std::string& value);
    std::string describe() const;

private:
    struct Choice {
        std::string text;
        int value;
    };
    struct Row {
        std::string key, caption, hint;
        enum Kind { Combo, Check, Slider } kind = Combo;
        std::vector<Choice> choices;  // Combo
        float min = 0, max = 1;       // Slider
        int label = 0;                // OptionLabel index (its control goes in ControlLoc[2 * label + 1])
        std::string tab;              // the page class
    };
    Object* on_target_texture_ = nullptr;  // the colour-blind spell cursor's on-target sparkle
    void load();
    int value_of(const Row& row) const;
    void store(const Row& row, int value);
    void add_rows(Object* page, const std::string& page_class);
    Object* add_control(Object* page, const Row& row);
    void show_value(Object* control, const Row& row);
    bool control_changed(Object* control);

    Runtime& rt_;
    std::vector<Row> rows_;
    std::map<Object*, const Row*> controls_;
    bool showing_ = false;  // the controls Lapifors added, by object
};

}  // namespace lapifors::vm
