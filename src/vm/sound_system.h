#pragma once

// What the original engine's audio subsystem (ALAudio) did with the sounds the
// scripts play: each sound comes from an actor and is heard from the camera.
//
// - PlaySound: full volume within the sound's radius, then falling off as
//   OpenAL's inverse distance model does (volume / (1 + (d - r) / r)); a sound
//   whose listener is more than 100 radii away when it starts is not played.
// - Sounds are panned left and right by where they are relative to the view.
// - Slots: an actor plays one sound per slot (other than SLOT_None); a new
//   one replaces it, unless the new one asks not to (bNoOverride).
// - Ambient sounds: any actor with an AmbientSound loops it while the listener
//   is within 100 of its SoundRadius, at SoundVolume / 255 and pitch
//   SoundPitch / 64.
// - Occlusion: a sound whose actor is behind level geometry (BSP; static
//   meshes too for OCCLUSION_StaticMeshes) has its radius cut to 35%,
//   changing smoothly.
// - Doppler (DopplerFactor 1 in the game's ini): a sound's pitch rises as
//   it and the listener approach each other and falls as they part.
// - The player's volume settings ([ALAudio.ALAudioSubsystem] SoundVolume,
//   AmbientVolume, MusicVolume, ReverseStereo), which the options menu sets.
//
// The constants come from the game's own Core.dll (GAudioDefaultRadius 80,
// GAudioMaxRadiusMultiplier 100) and its UnrealScript (TransientSound*).

#include <array>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "media/mixer.h"
#include "vm/runtime.h"

namespace lapifors::vm {

struct World;

class SoundSystem {
public:
    SoundSystem(Runtime& rt, media::Mixer& mixer) : rt_(rt), mixer_(mixer) {}

    // Where sounds are heard from: the camera. Rotation is pitch, yaw, roll
    // in radians; without a valid listener sounds play unpanned at full volume.
    struct Listener {
        bool valid = false;
        std::array<float, 3> location{};
        std::array<float, 3> rotation{};
    };

    void play(const SoundRequest& request, media::Mixer::Clip clip);
    void stop(Object* actor, Object* sound);
    // Once a frame, after the world ticks: moves the voices with their actors
    // and the listener, and starts and stops actors' ambient sounds.
    // `clip` gives a sound's decoded audio (null: none).
    void update(World* world, const Listener& listener, float dt,
                const std::function<media::Mixer::Clip(Object*)>& clip);
    // PAUSESOUNDS / UNPAUSESOUNDS (the pause menu): the level's sounds that
    // are playing are held until the menu closes. Music, and sounds started
    // while paused (menu clicks), play on.
    void pause_all(bool paused);
    bool paused() const { return paused_; }
    // The level is going away: its sounds stop (music does not).
    void clear_level();
    // Stops every effect voice (not ambient loops or music).
    void stop_effects();

    // Music and movie soundtracks: not positional.
    int play_music(media::Mixer::Clip clip, float fade_in, bool loop);
    void stop_music(int voice, float fade_out);
    int play_flat(media::Mixer::Clip clip);

    // The player's settings, read from the ini on each update.
    struct Settings {
        float sound_volume = 1, ambient_volume = 1, music_volume = 0.5f;
        float voice_scale = 1;  // speech (AllDialog sounds) on top of SoundVolume: Lapifors' Voice Volume
        bool reverse_stereo = false;
    };
    const Settings& settings() const { return settings_; }
    // Reads the volumes again (the options changed them).
    void reload_settings() { read_settings(); }

    // What is playing, for testing without an audio device.
    struct Stats {
        int effects = 0, ambients = 0, music = 0;
    };
    Stats stats() const;
    // A line per audible voice: its sound, actor, distance and gains.
    std::string describe() const;

    // The gains for a sound at `location` (exposed for tests).
    struct Mix {
        float gain = 1, pan = 0;  // pan: -1 left .. 1 right
    };
    static Mix spatialize(const Listener& l, const std::array<float, 3>& location, float radius);
    const Listener& listener() const { return listener_; }

private:
    struct Voice {
        int id = 0;
        Object* actor = nullptr;
        Object* sound = nullptr;
        int slot = 0;
        float volume = 1, radius = 300, pitch = 1;
        bool spatial = true;      // panned
        bool attenuate = true;    // falls off with distance
        bool stereo = false;      // stereo clips are never panned or attenuated
        bool ambient = false;
        std::array<float, 3> location{};
        float occlusion = 1, occlusion_target = 1;  // radius scale
        float next_occlusion_check = 0;
        float distance = 0;
        // Started before there was a listener (a level's first tick): silent
        // until the first one, then placed (or dropped if out of earshot).
        bool awaiting_listener = false;
        std::array<float, 3> velocity{};  // its actor's
        media::Mixer::Gains gains;
    };
    Runtime& rt_;
    media::Mixer& mixer_;
    Settings settings_;
    Listener listener_;
    std::array<float, 3> listener_velocity_{};
    std::array<float, 3> last_listener_{};
    bool have_last_listener_ = false;
    float doppler(const Voice& v) const;
    World* world_ = nullptr;
    float time_ = 0;
    std::map<int, Voice> voices_;                    // effects and ambient loops, by voice id
    std::map<std::pair<Object*, int>, int> slots_;   // (actor, slot) -> voice id
    std::map<Object*, int> ambients_;                // actor -> voice id
    std::map<int, float> music_;                     // voice id -> its own gain
    bool paused_ = false;
    std::vector<int> held_;                          // voices held by pause_all

    void read_settings();
    bool actor_location(Object* actor, std::array<float, 3>& out) const;
    media::Mixer::Gains gains_for(Voice& v);
    bool occluded(const Voice& v) const;
};

}  // namespace lapifors::vm
