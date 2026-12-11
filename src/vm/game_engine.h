#pragma once

// What the original game engine did around the scripts: load a map, log the
// local player in, create the console and the menu controller, run each frame
// (tick, then draw the HUD, console and menus onto a canvas), route input and
// console commands, and travel to other maps.

#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <vector>

#include "media/audio.h"
#include "media/mixer.h"
#include "media/movie.h"
#include "unreal/material.h"
#include "vm/canvas.h"
#include "vm/dev_menu.h"
#include "vm/enhanced_options.h"
#include "vm/gui.h"
#include "vm/runtime.h"
#include "vm/sound_system.h"
#include "vm/world.h"

namespace lapifors::vm {

class GameEngine {
public:
    explicit GameEngine(Runtime& rt);
    ~GameEngine();
    GameEngine(const GameEngine&) = delete;
    GameEngine& operator=(const GameEngine&) = delete;

    // What travels with the player to the next level (a travel with items):
    // the inventory carrier pawn's travel properties and its inventory, each
    // item's class and travel properties.
    struct Traveller {
        Class* cls = nullptr;
        std::vector<std::pair<std::pair<Property*, int>, Value>> props;
    };
    struct TravelInfo {
        Traveller carrier;
        std::vector<Traveller> items;
    };
    // Loads a map (a path to a .unr file) and logs the player in; `travel`
    // is what came along from the last level.
    bool start(const std::filesystem::path& map, std::string& error, const std::string& options = "",
               const TravelInfo* travel = nullptr);
    void tick(float dt);
    // Nothing of the level shows: a full-screen movie plays or the screen is faded to black.
    bool world_hidden();
    // Draws the frame's 2D layer (HUD, console, menus) into `out`.
    void draw(int width, int height, DrawList& out);

    void key_event(int key, int action, float delta = 0);
    void key_type(int key, const std::string& unicode);
    void mouse_move(float x, float y);
    // Mouse movement for looking around (not the menu pointer): screen
    // pixels, y down. It reaches the game as IK_MouseX/IK_MouseY axis input
    // at the next tick, as Unreal's viewport sends it.
    void mouse_look(float dx, float dy) { look_dx_ += dx, look_dy_ += dy; }

    // A console command from a script or the player; returns its reply.
    std::string exec(std::string_view command);
    // Turns on the game's own developer console and debug menu, which its
    // scripts keep behind a built-in flag (in memory only; no file changes).
    void enable_debug_console() { exec("set KWGame.KWVersion bDebugEnabled True"); }
    // A testing aid: the game's cutscene skip key (Enter) also skips the
    // cutscenes the game marks as unskippable, such as the train intro.
    void allow_any_cutscene_skip() { skip_any_cutscene_ = true; }
    // The interactive game: a skipped unskippable cutscene runs as fast as
    // this much time a frame allows.
    void set_fast_forward_budget(double ms) { fast_forward_budget_ms_ = ms; }
    bool fast_forwarding() const { return fast_forwarding_; }

    // Where the player sees from, as the game's PlayerCalcView says: Unreal
    // units, and pitch, yaw and roll in radians; fov is horizontal, in degrees.
    struct View {
        bool valid = false;
        std::array<float, 3> location{};
        std::array<float, 3> rotation{};
        float fov = 90;
    };
    // A testing aid: where the level's characters and triggers are, as their
    // collision cylinders (what the game moves and collides; nothing of how
    // they look).
    struct DebugShape {
        enum Kind { Player, Pawn, Trigger } kind = Pawn;
        std::array<float, 3> location{};
        float yaw = 0;  // radians
        float radius = 0, height = 0;  // CollisionRadius, CollisionHeight (half)
    };
    std::vector<DebugShape> debug_shapes();
    // The view as of the last tick: the game works it out once a frame (it
    // compares bTicked to see whether it already did).
    // The field of view is widened (or narrowed) by Options > Advanced >
    // Field of View outside cutscenes; scripts never see it.
    View view() const { return with_player_fov(blending_ ? blend_view_ : view_); }

    // Smooth drawing between ticks. The game logic ticks at a steady rate (60
    // a second, as the original ran with vsync at 60 Hz); a screen that draws
    // faster shows the world part way from the tick before to the last tick.
    // begin_blend(t) writes those in-between places (Location, Rotation,
    // main animation frame) into the actors for drawing, t from 0 (the tick
    // before) to 1 (the last tick); end_blend() puts the ticked values back
    // before anything else (scripts, the HUD) runs. Large jumps (teleports,
    // camera cuts, a new level) are not blended. Only with `blend_frames` on
    // (`lapifors run` turns it on) is each actor's pose kept after a tick.
    bool blend_frames = false;
    void begin_blend(float t);
    void end_blend();
    View blended_view(float t) const;
    // A testing aid: blends at t and puts everything back, counting actors
    // drawn in between, any drawn outside the span of their last tick, and
    // any value not restored exactly (which would leak into the game).
    struct BlendCheck {
        long blended = 0, outside = 0, not_restored = 0;
    };
    void check_blend(float t, BlendCheck& out);
    // The map being played (changes when the game travels).
    const std::filesystem::path& map_path() const { return map_path_; }
    // Counts levels started or loaded (a saved game of the same map, or the
    // same map entered again, is a new level with new objects).
    int level_serial() const { return level_serial_; }

    // Lapifors' developer tools menu (F1), when turned on.
    DevMenu& dev_tools() { return dev_; }

    World& world() { return *world_; }
    GuiSystem& gui() { return gui_; }
    // Lapifors' own options (Options > Advanced and the other tabs' empty places).
    EnhancedOptions& enhanced() { return enhanced_; }
    Object* player() const { return player_; }
    bool quit_requested() const { return quit_; }
    bool fullscreen = false;
    // Everything the game plays is mixed here; the audio device (if any)
    // pulls samples from it on its own thread.
    media::Mixer& mixer() { return mixer_; }
    SoundSystem& sound() { return sound_; }
    // Told of every sound a script starts (for the test observer).
    std::function<void(const SoundRequest&)> on_sound;
    // Observers of the music the game starts and stops (it plays through the
    // mixer either way).
    std::function<void(int handle, const media::AudioClip&, float fade_in, bool loop)> on_music_play;
    std::function<void(int handle, float fade_out)> on_music_stop;
    // The songs playing now, by the names the game asked for (a testing aid:
    // the verification harness checks music across loads and travel).
    std::vector<std::string> songs_playing() const {
        std::vector<std::string> out;
        for (const auto& [h, m] : music_playing_) out.push_back(m.stab ? m.name + " (stab)" : m.name);
        return out;
    }
    // Whether the level being played came from a saved game.
    bool level_from_save() const { return from_save_level_; }
    // The options menu asks for another screen size ("setres 800x600x32f"):
    // the size the game lays itself out at, and full screen or a window.
    std::function<void(int width, int height, bool fullscreen)> on_set_resolution;

private:
    friend class DevMenu;
    void create_viewport();
    // Saved games (as the original engine's): a save the player controller
    // queued (bQueuedToSaveGame, iSaveSlotID) is written after the tick, and
    // "open ?load=N" loads slot N in place of the level.
    std::map<Object*, std::string> engine_objects() const;
    void save_queued_game();
    TravelInfo collect_travel();
    void accept_travel(const TravelInfo& travel);
    bool load_game(int slot);
    bool first_tick_ = false;        // OnEnginePreFirstTick is still due
    int level_serial_ = 0;
    float saving_title_left_ = 0;  // seconds the "Saving" title (LevelAction 2) stays up
    static constexpr float kSavingTitleSeconds = 1.0f;
    bool loaded_from_save_ = false;  // ... and the level came from a saved game
    bool from_save_level_ = false;   // the level being played came from a saved game (stays set)
    View compute_view();
    View view_;
    // Smooth drawing (frame_blend.cpp): each actor's place after the tick
    // before and after the last tick, and the values begin_blend replaced.
    struct Pose {
        std::array<float, 3> location{};
        std::array<std::int32_t, 3> rotation{};
        NameId sequence = 0;
        float frame = 0;
    };
    std::unordered_map<Object*, Pose> pose_before_, pose_now_;
    struct Replaced {
        Object* actor;
        Pose pose;
    };
    std::vector<Replaced> replaced_;
    View view_before_, blend_view_;
    bool blending_ = false;
    int pose_serial_ = -1;
    void capture_poses();
    // Subtitles for every spoken line (captions.cpp).
    std::string caption_;
    float caption_left_ = 0;
    void register_caption_hooks();
    void show_caption(const std::string& line, std::string text, float seconds);
    // A short message where captions go ("Quick saved"), whatever the subtitle option.
    void show_notice(const std::string& text);
    // F5 / F8 with the Quick Save option on; true if the key was taken.
    bool quick_save_key(int key, int action);
    int quick_save_id();
    void tick_captions(float dt);
    void draw_caption(DrawList& out);
    View with_player_fov(View v) const;
    struct PoseSlots {
        int location = -1, rotation = -1;
    };
    std::unordered_map<Class*, PoseSlots> pose_slots_;
    PoseSlots pose_slots(Class* cls);
    bool login(std::string& error, const std::string& options);
    void travel(const std::string& url);

    Runtime& rt_;
    media::Mixer mixer_;
    SoundSystem sound_;
    std::unique_ptr<World> world_;
    // Enter skips any cutscene, also ones the game makes unskippable (a
    // quality-of-life change: it does nothing unless the player presses it).
    bool skip_any_cutscene_ = true;
    // Skipping a cutscene the game marks unskippable (NoBypass) does not use
    // the game's bypass, whose forced finish can reorder what the scripts
    // do (an encounter starting before the cutscene's exit commands).
    // Instead the world runs at many ticks a frame, silently, until the
    // cutscene ends: the same script order as watching it.
    bool fast_forwarding_ = false;
    int fast_forward_steps_ = 0;
    // 0: a fixed 60 ticks a frame (headless runs, so they stay repeatable);
    // otherwise ticks until this much wall time has gone in the frame, so
    // the window keeps drawing while a skipped cutscene runs on.
    double fast_forward_budget_ms_ = 0;
    bool cutscene_running() const;
    void tick_once(float dt);
    CanvasSystem canvas_;
    GuiSystem gui_;
    EnhancedOptions enhanced_{rt_};
    std::filesystem::path maps_dir_;
    std::filesystem::path map_path_;
    Object* viewport_ = nullptr;
    Object* master_ = nullptr;
    Object* console_ = nullptr;
    Object* canvas_object_ = nullptr;
    Object* player_ = nullptr;
    std::string pending_travel_;
    // Decoded game sounds, by Sound object (nullopt: could not be decoded).
    std::map<const Object*, media::Mixer::Clip> sounds_;
    media::Mixer::Clip sound_clip(Object* sound);
    // Decoded songs by lower-case name, and the handles still playing
    // (true: a stab, which plays over the song rather than replacing it).
    std::map<std::string, media::Mixer::Clip> songs_;
    media::Mixer::Clip song_clip(const std::string& name);
    struct Song {
        bool stab = false;
        int voice = 0;  // the mixer's
        std::string name;  // as the game named it
        float left = -1;   // seconds until a song that does not loop ends (-1: loops)
    };
    std::map<int, Song> music_playing_;
    int next_music_handle_ = 1;
    std::string current_song_;     // the last song started (not a stab)
    int current_song_handle_ = 0;
    int play_music(const std::string& song, float fade_in, bool loop, bool stab);
    void stop_music(int handle, float fade_out);
    // Key bindings ([Engine.Input] in the player's ini): what the original
    // engine's input system did with a key the interactions left alone.
    std::vector<int> held_keys_;
    float look_dx_ = 0, look_dy_ = 0;  // mouse movement since the last tick
    int input_key(std::string_view name);  // an EInputKey value by name ("MouseX"), -1 if none
    void bound_axis(int key, float delta);
    std::string key_binding(int key);
    std::string key_name(int key);  // EInputKey name without IK_ ("W", "LeftMouse")
    std::vector<std::string> expand_aliases(std::string_view commands, std::vector<std::string> open = {});
    void bound_key(int key, int action);
    void apply_held_axes();
    void exec_player_command(std::string_view command);
    // Movies playing (a HUD's full-screen movie, movie textures).
    struct PlayingMovie {
        Object* object = nullptr;               // the script's Movie
        std::unique_ptr<media::Movie> movie;    // null: the file could not be played
        double stand_in_end = 0;                // then: when it counts as finished
        bool loop = false;
        bool stop_at_end = false;
        bool paused = false;
        unreal::RgbaImage image;                // the frame on show, for drawing
        std::uint64_t image_serial = ~0ull;
        // The soundtrack's voice, which stops with the movie.
        media::Mixer* mixer = nullptr;
        int voice = 0;
        PlayingMovie() = default;
        PlayingMovie(const PlayingMovie&) = delete;
        PlayingMovie& operator=(const PlayingMovie&) = delete;
        ~PlayingMovie() {
            if (mixer && voice) mixer->stop(voice, 0.05f);
        }
    };
    void play_movie_sound(PlayingMovie& m);
    PlayingMovie* playing(Object* movie_object);
    void end_movie(Object* movie_object);  // stopped or done: MovieEnded
    void draw_movie(Object* hud, DrawList& out);
    void draw_screen_flash(DrawList& out);
    std::filesystem::path find_movie(const std::string& name) const;
    std::vector<std::unique_ptr<PlayingMovie>> movies_;
    bool quit_ = false;
    DevMenu dev_{*this};
};

// Natives that need the engine: console commands, interactions, movies.
void register_engine_loop_natives(Runtime& rt);

}  // namespace lapifors::vm
