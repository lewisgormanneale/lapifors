// Unit tests for the mixer and the positional sound rules (no game data).

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "media/mixer.h"
#include "vm/sound_system.h"

using lapifors::media::AudioClip;
using lapifors::media::Mixer;
using lapifors::vm::SoundSystem;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

// A mono clip of constant value at the mixer's rate.
std::shared_ptr<AudioClip> constant(std::size_t frames, std::int16_t value, int rate = Mixer::kRate) {
    auto c = std::make_shared<AudioClip>();
    c->sample_rate = rate;
    c->channels = 1;
    c->samples.assign(frames, value);
    return c;
}

std::vector<float> render(Mixer& m, std::size_t frames) {
    std::vector<float> out(frames * 2);
    m.render(out.data(), frames);
    return out;
}

void mixer_tests() {
    Mixer m;
    const int id = m.play(constant(1000, 16384), {0.5f, 1.0f, 1.0f});
    check(id != 0, "play returns a voice");
    auto out = render(m, 100);
    check(near(out[198], 0.25f) && near(out[199], 0.5f), "mono voice is scaled per ear");
    m.set(id, {1.0f, 0.0f, 1.0f});
    out = render(m, 100);
    check(near(out[198], 0.5f, 0.01f) && near(out[199], 0.0f, 0.01f), "new gains are reached by the end of a block");
    render(m, 1000);
    check(!m.playing(id) && m.voice_count() == 0, "a voice that is not looping ends");

    // Pitch 2 plays twice as fast.
    const int fast = m.play(constant(1000, 1000), {1, 1, 2.0f});
    render(m, 499);
    check(m.playing(fast), "pitched voice still playing at half its length");
    render(m, 2);
    check(!m.playing(fast), "pitched voice ends at half its length");

    // A clip at half the rate lasts twice as long.
    const int slow = m.play(constant(1000, 1000, Mixer::kRate / 2), {1, 1, 1});
    render(m, 1990);
    check(m.playing(slow), "half-rate clip lasts twice as long");
    render(m, 20);

    // Looping, and stopping with a fade.
    const int loop = m.play(constant(10, 1000), {1, 1, 1}, true);
    render(m, 5000);
    check(m.playing(loop), "looping voice keeps playing");
    m.stop(loop, 0.01f);
    check(!m.playing(loop), "a stopping voice no longer counts as playing");
    render(m, Mixer::kRate / 50);
    check(m.voice_count() == 0, "a stopped voice is gone once faded");

    // Fading in starts silent.
    m.play(constant(Mixer::kRate, 16384), {1, 1, 1}, false, 1.0f);
    out = render(m, 10);
    check(out[0] < 0.01f, "fade in starts silent");
    out = render(m, Mixer::kRate / 2);
    check(near(out.back(), 0.25f, 0.02f), "fade in is half way after half its time");
    m.stop_all();
    render(m, 1000);

    // A paused voice falls silent and holds its place; unpaused, it carries on.
    const int held = m.play(constant(2000, 16384), {1, 1, 1});
    render(m, 100);
    m.pause(held, true);
    out = render(m, 1000);
    check(near(out.back(), 0) && m.playing(held), "a paused voice is silent but still playing");
    render(m, 5000);
    check(m.playing(held), "a paused voice does not run out");
    m.pause(held, false);
    out = render(m, 500);
    check(near(out.back(), 0.5f, 0.01f), "an unpaused voice is heard again");
    render(m, 2000);
    check(!m.playing(held), "an unpaused voice plays to its end");

    // Mixed output is clamped.
    m.play(constant(100, 32000), {1, 1, 1});
    m.play(constant(100, 32000), {1, 1, 1});
    out = render(m, 10);
    check(out[0] <= 1.0f, "mix is clamped");
}

void spatial_tests() {
    SoundSystem::Listener l;
    l.valid = true;  // at the origin, looking along +X
    auto mix = SoundSystem::spatialize(l, {100, 0, 0}, 300);
    check(near(mix.gain, 1) && near(mix.pan, 0), "inside the radius: full volume, ahead: centred");
    mix = SoundSystem::spatialize(l, {600, 0, 0}, 300);
    check(near(mix.gain, 0.5f), "twice the radius: half volume");
    mix = SoundSystem::spatialize(l, {0, 1000, 0}, 300);
    check(near(mix.pan, 1), "+Y is to the right");
    mix = SoundSystem::spatialize(l, {0, -1000, 0}, 300);
    check(near(mix.pan, -1), "-Y is to the left");
    l.rotation[1] = 3.14159265f / 2;  // looking along +Y
    mix = SoundSystem::spatialize(l, {1000, 0, 0}, 300);
    check(near(mix.pan, -1), "turned right, +X is on the left");
    mix = SoundSystem::spatialize(l, {0, 10, 0}, 300);
    check(std::fabs(mix.pan) < 0.5f, "a very close sound is hardly panned");
    SoundSystem::Listener none;
    mix = SoundSystem::spatialize(none, {5000, 0, 0}, 10);
    check(near(mix.gain, 1) && near(mix.pan, 0), "no listener: unchanged");
}

}  // namespace

int main() {
    mixer_tests();
    spatial_tests();
    if (failures) return 1;
    std::printf("audio mix tests passed\n");
    return 0;
}
