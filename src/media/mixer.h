#pragma once

// A software mixer: every sound the game plays (effects, dialogue, ambient
// loops, music, movie soundtracks) is a voice with its own left and right
// gain and pitch, mixed into one stereo stream. The engine changes a voice's
// gains each frame as the sound or the listener moves; the audio device (or a
// test) pulls mixed samples from another thread.

#include <cstddef>
#include <map>
#include <memory>
#include <mutex>

#include "media/audio.h"

namespace lapifors::media {

class Mixer {
public:
    static constexpr int kRate = 48000;  // output sample rate (stereo, float)
    using Clip = std::shared_ptr<const AudioClip>;

    struct Gains {
        float left = 1, right = 1;
        float pitch = 1;  // playback speed: 2 is an octave up and twice as fast
    };

    // Starts a clip; returns its voice id (never 0), or 0 for an empty clip.
    // A voice fading in starts silent and reaches its gains after fade_in seconds.
    int play(Clip clip, Gains gains, bool loop = false, float fade_in = 0);
    // New gains for a voice; the change is spread over the next block of
    // samples so that it does not click.
    void set(int id, Gains gains);
    // Stops a voice, fading it out over the given seconds (0: at once, which
    // still ramps over a few milliseconds).
    void stop(int id, float fade_out = 0);
    void stop_all(float fade_out = 0);
    bool playing(int id) const;
    // Holds a voice where it is (fading out over a few milliseconds) or lets
    // it carry on. A held voice is still playing, just not heard.
    void pause(int id, bool paused);
    std::size_t voice_count() const;

    // Mixes the next `frames` stereo frames (interleaved left, right) into
    // `out`, overwriting it. Called from the audio thread.
    void render(float* out, std::size_t frames);

private:
    struct Voice {
        Clip clip;
        double pos = 0;  // in source frames
        bool loop = false;
        float left = 0, right = 0;          // the gains as of the last sample mixed
        Gains target;
        float fade = 1, fade_target = 1, fade_step = 0;  // per output frame
        bool stopping = false;
        bool paused = false;
        float hold = 1;  // 1 playing, 0 held; ramps so a pause does not click
    };
    mutable std::mutex mutex_;
    std::map<int, Voice> voices_;
    int next_id_ = 1;
};

}  // namespace lapifors::media
