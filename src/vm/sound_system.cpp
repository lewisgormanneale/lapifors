#include "vm/sound_system.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "unreal/bsp_trace.h"
#include "vm/names.h"
#include "vm/world.h"

namespace lapifors::vm {

namespace {

// From the game's Core.dll.
constexpr float kDefaultRadius = 80;         // GAudioDefaultRadius
constexpr float kMaxRadiusMultiplier = 100;  // GAudioMaxRadiusMultiplier
// ALAudio's Rolloff (the game's Default.ini sets 1.0).
constexpr float kRolloff = 1;
// Occlusion: an occluded sound's radius shrinks to this share, over about
// this many seconds; the line of sight is checked this often.
constexpr float kOccludedRadius = 0.35f;
constexpr float kOcclusionSeconds = 0.3f;
constexpr float kOcclusionInterval = 0.1f;
// A sound closer than this is hardly panned (it is all around the listener).
constexpr float kPanDistance = 48;
// Doppler: the speed of sound in Unreal units (about 52.5 to a metre) and the
// game's DopplerFactor; listener jumps faster than this many units per
// second are camera cuts, not motion.
constexpr float kSpeedOfSound = 343.3f * 52.5f;
constexpr float kDopplerFactor = 1;
constexpr float kMaxListenerSpeed = 3000;
// Looping ambient sounds start and stop with a short fade.
constexpr float kAmbientFade = 0.1f;

enum Occlusion { kOcclusionDefault = 0, kOcclusionNone = 1, kOcclusionBsp = 2, kOcclusionStaticMeshes = 3 };

bool vec3(const Value& v, std::array<float, 3>& out) {
    if (v.elems.size() < 3) return false;
    for (std::size_t i = 0; i < 3; ++i) out[i] = v.elems[i].as_float();
    return true;
}

float parse_float(const std::optional<std::string>& s, float fallback) {
    if (!s || s->empty()) return fallback;
    char* end = nullptr;
    const float f = std::strtof(s->c_str(), &end);
    return end == s->c_str() ? fallback : f;
}

bool parse_bool(const std::optional<std::string>& s, bool fallback) {
    if (!s || s->empty()) return fallback;
    const char c = static_cast<char>(std::tolower(static_cast<unsigned char>((*s)[0])));
    return c == 't' || c == '1' || c == 'y';
}

}  // namespace

SoundSystem::Mix SoundSystem::spatialize(const Listener& l, const std::array<float, 3>& location, float radius) {
    Mix m;
    if (!l.valid) return m;
    const float dx = location[0] - l.location[0], dy = location[1] - l.location[1], dz = location[2] - l.location[2];
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    radius = std::max(radius, 1.0f);
    m.gain = d <= radius ? 1.0f : 1.0f / (1.0f + kRolloff * (d - radius) / radius);
    if (d > 0.001f) {
        // Unreal's axes: X forward, Y right, Z up; yaw turns towards +Y.
        const float yaw = l.rotation[1];
        const float right = (dx * -std::sin(yaw) + dy * std::cos(yaw)) / d;
        m.pan = std::clamp(right, -1.0f, 1.0f) * std::min(1.0f, d / kPanDistance);
    }
    return m;
}

void SoundSystem::read_settings() {
    unreal::IniFile& ini = rt_.config();
    const std::string section = ini.get("Engine.Engine", "AudioDevice").value_or("ALAudio.ALAudioSubsystem");
    settings_.sound_volume = std::clamp(parse_float(ini.get(section, "SoundVolume"), 1.0f), 0.0f, 1.0f);
    settings_.ambient_volume = std::clamp(parse_float(ini.get(section, "AmbientVolume"), 1.0f), 0.0f, 1.0f);
    settings_.music_volume = std::clamp(parse_float(ini.get(section, "MusicVolume"), 0.5f), 0.0f, 1.0f);
    settings_.reverse_stereo = parse_bool(ini.get(section, "ReverseStereo"), false);
    // Lapifors' Voice Volume (Options > Sound & Video): a share of the above
    // for speech; 100 plays it as the original.
    settings_.voice_scale = std::clamp(parse_float(rt_.config("User").get("Lapifors.Enhanced", "VoiceVolume"), 100.0f), 0.0f, 100.0f) / 100.0f;
}

bool SoundSystem::actor_location(Object* actor, std::array<float, 3>& out) const {
    if (!actor || rt_.prop(actor, "bDeleteMe").as_bool()) return false;
    return vec3(rt_.prop(actor, "Location"), out);
}

bool SoundSystem::occluded(const Voice& v) const {
    if (!world_ || !listener_.valid || !v.actor) return false;
    const int mode = rt_.prop(v.actor, "SoundOcclusion").as_int();
    if (mode == kOcclusionNone) return false;
    // The segment stops short of both ends: a sound's actor often stands
    // right against a wall or floor.
    unreal::Vec3 a{listener_.location[0], listener_.location[1], listener_.location[2]};
    unreal::Vec3 b{v.location[0], v.location[1], v.location[2]};
    const float d = std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]) + (b[2] - a[2]) * (b[2] - a[2]));
    if (d < 32) return false;
    const float trim = 16 / d;
    unreal::Vec3 s{}, e{};
    for (std::size_t i = 0; i < 3; ++i) {
        s[i] = a[i] + (b[i] - a[i]) * trim;
        e[i] = b[i] + (a[i] - b[i]) * trim;
    }
    if (mode == kOcclusionStaticMeshes) return world_->trace(s, e).has_value();
    return world_->model && unreal::bsp_line_trace(*world_->model, s, e).has_value();
}

// The pitch factor for a moving sound and listener (OpenAL's formula).
float SoundSystem::doppler(const Voice& v) const {
    if (!listener_.valid || v.distance < 1) return 1;
    std::array<float, 3> dir{};
    for (std::size_t i = 0; i < 3; ++i) dir[i] = (v.location[i] - listener_.location[i]) / v.distance;
    float vl = 0, vs = 0;  // towards the source / away from the listener
    for (std::size_t i = 0; i < 3; ++i) {
        vl += listener_velocity_[i] * dir[i];
        vs += v.velocity[i] * dir[i];
    }
    const float c = kSpeedOfSound / kDopplerFactor;
    vl = std::clamp(vl, -c * 0.5f, c * 0.5f);
    vs = std::clamp(vs, -c * 0.5f, c * 0.5f);
    return std::clamp((c + vl) / (c + vs), 0.5f, 2.0f);
}

media::Mixer::Gains SoundSystem::gains_for(Voice& v) {
    float gain = v.volume, pan = 0;
    if (listener_.valid) {
        const float dx = v.location[0] - listener_.location[0], dy = v.location[1] - listener_.location[1],
                    dz = v.location[2] - listener_.location[2];
        v.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    if (!v.stereo && (v.attenuate || v.spatial)) {
        const Mix m = spatialize(listener_, v.location, v.radius * v.occlusion);
        if (v.attenuate) gain *= m.gain;
        if (v.spatial) pan = m.pan;
    }
    if (settings_.reverse_stereo) pan = -pan;
    // Equal power panning, scaled so that a sound straight ahead keeps its
    // full volume in both ears.
    const float angle = (pan + 1) * 0.78539816f;
    media::Mixer::Gains g;
    g.left = gain * std::min(1.0f, std::cos(angle) * 1.41421356f);
    g.right = gain * std::min(1.0f, std::sin(angle) * 1.41421356f);
    g.pitch = v.pitch * (v.spatial && !v.stereo ? doppler(v) : 1.0f);
    return g;
}

void SoundSystem::play(const SoundRequest& r, media::Mixer::Clip clip) {
    if (!clip || !r.sound) return;
    Voice v;
    v.actor = r.actor;
    v.sound = r.sound;
    v.slot = r.slot;
    // A pawn's sounds are scaled by its SoundDampening.
    float volume = r.volume;
    if (r.actor && rt_.prop(r.actor, "SoundDampening").type == ValueType::Float)
        volume *= rt_.prop(r.actor, "SoundDampening").f;
    v.volume = std::clamp(volume, 0.0f, 1.0f) * settings_.sound_volume;
    // Speech: the game loads every spoken line from the AllDialog package.
    if (settings_.voice_scale != 1.0f) {
        std::string path = rt_.path_name(r.sound).substr(0, 10);
        for (char& ch : path) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (path == "alldialog.") v.volume *= settings_.voice_scale;
    }
    v.radius = r.radius > 0 ? r.radius : kDefaultRadius;
    v.pitch = std::clamp(r.pitch > 0 ? r.pitch : 1.0f, 0.5f, 2.0f);
    v.spatial = !r.no3d;
    v.attenuate = r.attenuate && !r.no3d;
    v.stereo = clip->channels > 1;
    const bool located = actor_location(r.actor, v.location);
    if (!located) v.spatial = v.attenuate = false;
    // Out of earshot when it starts: never heard, even if the listener comes closer.
    if (located && listener_.valid && !r.no3d) {
        const float dx = v.location[0] - listener_.location[0], dy = v.location[1] - listener_.location[1],
                    dz = v.location[2] - listener_.location[2];
        const float max = v.radius * kMaxRadiusMultiplier;
        if (dx * dx + dy * dy + dz * dz > max * max) return;
    }
    // One sound per slot and actor.
    if (r.actor && r.slot != 0) {
        auto it = slots_.find({r.actor, r.slot});
        if (it != slots_.end()) {
            if (mixer_.playing(it->second)) {
                if (r.no_override) return;
                mixer_.stop(it->second);
            }
            voices_.erase(it->second);
            slots_.erase(it);
        }
    }
    v.occlusion = v.occlusion_target = occluded(v) ? kOccludedRadius : 1.0f;
    v.next_occlusion_check = time_ + kOcclusionInterval;
    v.gains = gains_for(v);
    // A level's first tick runs before the camera has a place, and a sound
    // heard from nowhere would play at full volume however far away it is.
    if (located && !listener_.valid && !r.no3d) {
        v.awaiting_listener = true;
        v.gains.left = v.gains.right = 0;
    }
    v.id = mixer_.play(std::move(clip), v.gains);
    if (!v.id) return;
    if (r.actor && r.slot != 0) slots_[{r.actor, r.slot}] = v.id;
    voices_[v.id] = v;
}

void SoundSystem::stop(Object* actor, Object* sound) {
    for (auto it = voices_.begin(); it != voices_.end();) {
        const Voice& v = it->second;
        if (!v.ambient && v.actor == actor && (!sound || v.sound == sound)) {
            mixer_.stop(v.id);
            if (v.slot) slots_.erase({v.actor, v.slot});
            it = voices_.erase(it);
        } else {
            ++it;
        }
    }
}

void SoundSystem::pause_all(bool paused) {
    if (paused == paused_) return;
    paused_ = paused;
    if (paused) {
        for (const auto& [id, v] : voices_) {
            mixer_.pause(id, true);
            held_.push_back(id);
        }
    } else {
        for (const int id : held_) mixer_.pause(id, false);
        held_.clear();
    }
}

void SoundSystem::update(World* world, const Listener& listener, float dt,
                         const std::function<media::Mixer::Clip(Object*)>& clip) {
    world_ = world;
    listener_ = listener;
    time_ += dt;
    // The listener's velocity, from how far the camera moved.
    listener_velocity_ = {};
    if (listener.valid && have_last_listener_ && dt > 0) {
        std::array<float, 3> vel{};
        float speed2 = 0;
        for (std::size_t i = 0; i < 3; ++i) {
            vel[i] = (listener.location[i] - last_listener_[i]) / dt;
            speed2 += vel[i] * vel[i];
        }
        if (speed2 < kMaxListenerSpeed * kMaxListenerSpeed) listener_velocity_ = vel;
    }
    have_last_listener_ = listener.valid;
    last_listener_ = listener.location;
    read_settings();
    for (auto& [id, gain] : music_) {
        (void)gain;
        mixer_.set(id, {settings_.music_volume, settings_.music_volume, 1});
    }
    std::erase_if(music_, [&](const auto& e) { return !mixer_.playing(e.first); });

    // Actors' ambient sounds: on while the listener is within earshot.
    std::map<Object*, int> wanted;
    if (world) {
        const float ambient_scale = settings_.ambient_volume;
        for (Object* a : world->actors) {
            Object* sound = rt_.prop(a, "AmbientSound").o;
            if (!sound) continue;
            std::array<float, 3> loc{};
            if (!actor_location(a, loc)) continue;
            const float radius = std::max(rt_.prop(a, "SoundRadius").as_float(), 1.0f);
            if (listener.valid) {
                const float dx = loc[0] - listener.location[0], dy = loc[1] - listener.location[1],
                            dz = loc[2] - listener.location[2];
                const float max = radius * kMaxRadiusMultiplier;
                if (dx * dx + dy * dy + dz * dz > max * max) continue;
            }
            const float volume = static_cast<float>(rt_.prop(a, "SoundVolume").as_int() & 0xFF) / 255.0f *
                                 (rt_.prop(a, "bFullVolume").as_bool() ? 1.0f : ambient_scale);
            const float pitch = std::clamp(static_cast<float>(rt_.prop(a, "SoundPitch").as_int() & 0xFF), 32.0f, 128.0f) / 64.0f;
            auto it = ambients_.find(a);
            Voice* v = nullptr;
            if (it != ambients_.end()) {
                auto vit = voices_.find(it->second);
                if (vit != voices_.end() && vit->second.sound == sound && mixer_.playing(it->second)) v = &vit->second;
            }
            if (!v) {
                if (it != ambients_.end()) {
                    mixer_.stop(it->second, kAmbientFade);
                    voices_.erase(it->second);
                }
                media::Mixer::Clip c = clip(sound);
                if (!c) continue;
                Voice nv;
                nv.actor = a;
                nv.sound = sound;
                nv.ambient = true;
                nv.stereo = c->channels > 1;
                nv.location = loc;
                nv.radius = radius;
                nv.volume = volume;
                nv.pitch = pitch;
                nv.spatial = nv.attenuate = listener.valid;
                nv.occlusion = nv.occlusion_target = occluded(nv) ? kOccludedRadius : 1.0f;
                nv.gains = gains_for(nv);
                nv.id = mixer_.play(std::move(c), nv.gains, true, kAmbientFade);
                if (!nv.id) continue;
                voices_[nv.id] = nv;
                v = &voices_[nv.id];
                if (paused_) {
                    mixer_.pause(nv.id, true);
                    held_.push_back(nv.id);
                }
            }
            v->radius = radius;
            v->volume = volume;
            v->pitch = pitch;
            wanted[a] = v->id;
        }
    }
    for (const auto& [actor, id] : ambients_)
        if (!wanted.count(actor) || wanted[actor] != id) {
            mixer_.stop(id, kAmbientFade);
            voices_.erase(id);
        }
    ambients_ = std::move(wanted);

    // Every voice follows its actor (a destroyed actor's sound stays where it
    // was) and the listener.
    const float occlusion_step = dt / kOcclusionSeconds * (1 - kOccludedRadius);
    for (auto it = voices_.begin(); it != voices_.end();) {
        Voice& v = it->second;
        if (!mixer_.playing(v.id)) {
            if (v.slot && !v.ambient) {
                auto s = slots_.find({v.actor, v.slot});
                if (s != slots_.end() && s->second == v.id) slots_.erase(s);
            }
            it = voices_.erase(it);
            continue;
        }
        if (actor_location(v.actor, v.location)) vec3(rt_.prop(v.actor, "Velocity"), v.velocity);
        else v.velocity = {};
        if (v.awaiting_listener) {
            if (!listener_.valid) {
                ++it;
                continue;
            }
            v.awaiting_listener = false;
            const float dx = v.location[0] - listener_.location[0], dy = v.location[1] - listener_.location[1],
                        dz = v.location[2] - listener_.location[2];
            const float max = v.radius * kMaxRadiusMultiplier;
            if (dx * dx + dy * dy + dz * dz > max * max) {
                mixer_.stop(v.id);
                if (v.slot) {
                    auto s = slots_.find({v.actor, v.slot});
                    if (s != slots_.end() && s->second == v.id) slots_.erase(s);
                }
                it = voices_.erase(it);
                continue;
            }
            v.occlusion = v.occlusion_target = occluded(v) ? kOccludedRadius : 1.0f;
        }
        if (time_ >= v.next_occlusion_check) {
            v.occlusion_target = occluded(v) ? kOccludedRadius : 1.0f;
            v.next_occlusion_check = time_ + kOcclusionInterval;
        }
        if (v.occlusion < v.occlusion_target) v.occlusion = std::min(v.occlusion_target, v.occlusion + occlusion_step);
        else if (v.occlusion > v.occlusion_target) v.occlusion = std::max(v.occlusion_target, v.occlusion - occlusion_step);
        v.gains = gains_for(v);
        mixer_.set(v.id, v.gains);
        ++it;
    }
}

void SoundSystem::stop_effects() {
    for (auto it = voices_.begin(); it != voices_.end();) {
        if (it->second.ambient) {
            ++it;
            continue;
        }
        mixer_.stop(it->first, 0.05f);
        std::erase_if(slots_, [&](const auto& e) { return e.second == it->first; });
        it = voices_.erase(it);
    }
}

void SoundSystem::clear_level() {
    for (const auto& [id, v] : voices_) mixer_.stop(id, 0.05f);
    voices_.clear();
    slots_.clear();
    ambients_.clear();
    held_.clear();
    paused_ = false;
    world_ = nullptr;
    have_last_listener_ = false;
    listener_.valid = false;  // the old level's camera says nothing about the new one
}

int SoundSystem::play_music(media::Mixer::Clip clip, float fade_in, bool loop) {
    read_settings();
    const float g = settings_.music_volume;
    const int id = mixer_.play(std::move(clip), {g, g, 1}, loop, fade_in);
    if (id) music_[id] = g;
    return id;
}

void SoundSystem::stop_music(int voice, float fade_out) {
    mixer_.stop(voice, fade_out);
    music_.erase(voice);
}

int SoundSystem::play_flat(media::Mixer::Clip clip) { return mixer_.play(std::move(clip), {1, 1, 1}); }

SoundSystem::Stats SoundSystem::stats() const {
    Stats s;
    for (const auto& [id, v] : voices_) (v.ambient ? s.ambients : s.effects)++;
    s.music = static_cast<int>(music_.size());
    return s;
}

std::string SoundSystem::describe() const {
    std::string out;
    char line[256];
    for (const auto& [id, v] : voices_) {
        std::snprintf(line, sizeof line, "%-8s %-32s %-28s dist %6.0f radius %6.0f%s  L %.3f R %.3f pitch %.2f\n",
                      v.ambient ? "ambient" : "effect", name_text(v.sound ? v.sound->name : 0).c_str(),
                      v.actor ? name_text(v.actor->name).c_str() : "-", v.distance, v.radius,
                      v.occlusion < 1 ? " (occluded)" : "", v.gains.left, v.gains.right, v.gains.pitch);
        out += line;
        if (std::find(held_.begin(), held_.end(), id) != held_.end()) out.insert(out.size() - 1, "  (paused)");
    }
    return out;
}

}  // namespace lapifors::vm
