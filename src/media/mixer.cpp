#include "media/mixer.h"

#include <algorithm>
#include <cmath>

namespace lapifors::media {

namespace {

// Even an instant stop or start ramps over this long, so it does not click.
constexpr float kMinRamp = 0.005f;

float step_for(float seconds) { return 1.0f / (std::max(seconds, kMinRamp) * static_cast<float>(Mixer::kRate)); }

}  // namespace

int Mixer::play(Clip clip, Gains gains, bool loop, float fade_in) {
    if (!clip || clip->channels < 1 || clip->sample_rate <= 0 || clip->frames() == 0) return 0;
    std::lock_guard lock(mutex_);
    const int id = next_id_++;
    Voice& v = voices_[id];
    v.clip = std::move(clip);
    v.loop = loop;
    v.target = gains;
    v.left = gains.left;
    v.right = gains.right;
    v.fade = fade_in > 0 ? 0.0f : 1.0f;
    v.fade_target = 1;
    v.fade_step = step_for(fade_in);
    return id;
}

void Mixer::set(int id, Gains gains) {
    std::lock_guard lock(mutex_);
    if (auto it = voices_.find(id); it != voices_.end()) it->second.target = gains;
}

void Mixer::stop(int id, float fade_out) {
    std::lock_guard lock(mutex_);
    auto it = voices_.find(id);
    if (it == voices_.end()) return;
    Voice& v = it->second;
    v.stopping = true;
    v.fade_target = 0;
    v.fade_step = step_for(fade_out);
}

void Mixer::stop_all(float fade_out) {
    std::lock_guard lock(mutex_);
    for (auto& [id, v] : voices_) {
        v.stopping = true;
        v.fade_target = 0;
        v.fade_step = step_for(fade_out);
    }
}

bool Mixer::playing(int id) const {
    std::lock_guard lock(mutex_);
    auto it = voices_.find(id);
    return it != voices_.end() && !it->second.stopping;
}

void Mixer::pause(int id, bool paused) {
    std::lock_guard lock(mutex_);
    if (auto it = voices_.find(id); it != voices_.end()) it->second.paused = paused;
}

std::size_t Mixer::voice_count() const {
    std::lock_guard lock(mutex_);
    return voices_.size();
}

void Mixer::render(float* out, std::size_t frames) {
    std::fill(out, out + frames * 2, 0.0f);
    if (frames == 0) return;
    std::lock_guard lock(mutex_);
    const float inv = 1.0f / static_cast<float>(frames);
    for (auto it = voices_.begin(); it != voices_.end();) {
        Voice& v = it->second;
        if (v.paused && v.hold <= 0) {
            if (v.stopping) it = voices_.erase(it);
            else ++it;
            continue;
        }
        const float hold_step = 1.0f / (0.005f * kRate);
        const AudioClip& c = *v.clip;
        const std::size_t n = c.frames();
        const int ch = c.channels;
        const double step = static_cast<double>(c.sample_rate) / kRate * std::clamp(v.target.pitch, 0.1f, 4.0f);
        // Gains move to their targets over this block.
        const float dl = (v.target.left - v.left) * inv, dr = (v.target.right - v.right) * inv;
        bool ended = false;
        for (std::size_t f = 0; f < frames; ++f) {
            if (v.pos >= static_cast<double>(n)) {
                if (!v.loop) {
                    ended = true;
                    break;
                }
                v.pos = std::fmod(v.pos, static_cast<double>(n));
            }
            const auto i0 = static_cast<std::size_t>(v.pos);
            const std::size_t i1 = i0 + 1 < n ? i0 + 1 : (v.loop ? 0 : i0);
            const float t = static_cast<float>(v.pos - static_cast<double>(i0));
            auto sample = [&](std::size_t i, int k) { return c.samples[i * static_cast<std::size_t>(ch) + static_cast<std::size_t>(k)] * (1.0f / 32768.0f); };
            const float l0 = sample(i0, 0), l1 = sample(i1, 0);
            float l = l0 + (l1 - l0) * t, r = l;
            if (ch > 1) {
                const float r0 = sample(i0, 1), r1 = sample(i1, 1);
                r = r0 + (r1 - r0) * t;
            }
            v.left += dl;
            v.right += dr;
            if (v.fade != v.fade_target)
                v.fade = v.fade < v.fade_target ? std::min(v.fade_target, v.fade + v.fade_step)
                                                : std::max(v.fade_target, v.fade - v.fade_step);
            v.hold = v.paused ? std::max(0.0f, v.hold - hold_step) : std::min(1.0f, v.hold + hold_step);
            out[f * 2] += l * v.left * v.fade * v.hold;
            out[f * 2 + 1] += r * v.right * v.fade * v.hold;
            v.pos += step;
            if (v.paused && v.hold <= 0) break;
        }
        v.left = v.target.left;
        v.right = v.target.right;
        if (ended || (v.stopping && v.fade <= 0)) it = voices_.erase(it);
        else ++it;
    }
    for (std::size_t i = 0; i < frames * 2; ++i) out[i] = std::clamp(out[i], -1.0f, 1.0f);
}

}  // namespace lapifors::media
