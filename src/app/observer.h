// The verification harness's observation log (`lapifors vm --boot ...
// --observe FILE`): one JSON object per line, written as the game runs, that
// tools/verify/verify.py checks a scenario's checkpoints against. It records
// what the engine did, never what a test hoped for:
//
//   {"t":12.0,"k":"level","map":"HP3_Adv1Express","serial":2,"from_save":false}
//   {"t":12.0,"k":"music","op":"start","song":"hogwarts_intro"}
//   {"t":30.5,"k":"sample", ...player, view, songs, effects...}
//   {"t":31.0,"k":"state","actor":"Harry0","state":"stateIdle"}
//   {"t":31.0,"k":"spawn","actor":"Emitter12","class":"SpellHitRed"}
//   {"t":40.0,"k":"log","msg":"ScriptLog: ..."}
//
// Times are game seconds since the run began (the same clock as --key etc.).
// See docs/VERIFICATION.md.
#pragma once

#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "platform/text.h"
#include "app/actor_draw.h"
#include "unreal/fire_texture.h"
#include "unreal/material.h"
#include "vm/game_engine.h"
#include "vm/particles.h"
#include "vm/runtime.h"
#include "vm/world.h"

namespace lapifors::app {

class Observer {
public:
    // Actors or classes named in `watch` have their state changes and spawns
    // and destroys logged (the player's pawn and controller always are; any
    // actor whose class is an Emitter or a Projectile is too).
    bool open(const std::string& file, std::vector<std::string> watch, float sample_every) {
        out_ = std::fopen(file.c_str(), "w");
        watch_ = std::move(watch);
        every_ = sample_every > 0 ? sample_every : 0.5f;
        return out_ != nullptr;
    }
    ~Observer() {
        if (out_) std::fclose(out_);
    }
    bool active() const { return out_ != nullptr; }

    void log(float t, const std::string& msg) {
        if (!out_) return;
        std::fprintf(out_, "{\"t\":%.3f,\"k\":\"log\",\"msg\":%s}\n", t, quote(msg).c_str());
    }
    // An input the run fed the game (so a report can show what drove it).
    void input(float t, const std::string& what) {
        if (!out_) return;
        std::fprintf(out_, "{\"t\":%.3f,\"k\":\"input\",\"what\":%s}\n", t, quote(what).c_str());
    }
    // A property read the scenario asked for (--sample T,ACTOR.Prop).
    void prop(float t, const std::string& actor, const std::string& name, const std::string& value, bool found) {
        if (!out_) return;
        std::fprintf(out_, "{\"t\":%.3f,\"k\":\"prop\",\"actor\":%s,\"prop\":%s,\"value\":%s,\"found\":%s}\n", t,
                     quote(actor).c_str(), quote(name).c_str(), quote(value).c_str(), found ? "true" : "false");
    }

    // A sound a script started: how loud it starts for the listener (its
    // volume, scaled by distance fall-off unless it plays flat).
    void sound(float t, vm::Runtime& rt, const vm::SoundRequest& r, const vm::SoundSystem::Listener& l) {
        if (!out_ || !r.sound) return;
        float gain = r.volume, dist = -1;
        if (r.actor && !r.no3d) {
            const vm::Value& loc = rt.prop(r.actor, "Location");
            if (loc.elems.size() >= 3 && l.valid) {
                const std::array<float, 3> at{loc.elems[0].as_float(), loc.elems[1].as_float(), loc.elems[2].as_float()};
                dist = std::sqrt((at[0] - l.location[0]) * (at[0] - l.location[0]) +
                                 (at[1] - l.location[1]) * (at[1] - l.location[1]) +
                                 (at[2] - l.location[2]) * (at[2] - l.location[2]));
                if (r.attenuate) gain *= vm::SoundSystem::spatialize(l, at, r.radius > 0 ? r.radius : 80).gain;
            } else if (loc.elems.size() >= 3) {
                gain = 0;  // no listener yet: held silent until there is one, then placed
            }
        }
        std::fprintf(out_, "{\"t\":%.3f,\"k\":\"sound\",\"sound\":%s,\"actor\":%s,\"flat\":%s,\"dist\":%.0f,\"radius\":%.0f,\"gain\":%.4f}\n", t,
                     quote(vm::name_text(r.sound->name)).c_str(), quote(r.actor ? vm::name_text(r.actor->name) : std::string()).c_str(),
                     r.no3d ? "true" : "false", dist, r.radius, gain);
    }

    // The text lines the run's last frame drew, each marked when a later
    // picture covers it (what a player would not see).
    void texts(float t, const vm::DrawList& frame) {
        if (!out_) return;
        for (const auto& x : frame.texts)
            std::fprintf(out_, "{\"t\":%.3f,\"k\":\"text\",\"text\":%s,\"x\":%.0f,\"y\":%.0f,\"covered\":%s}\n", t,
                         quote(x.text).c_str(), x.x, x.y, frame.covered(x) ? "true" : "false");
    }

    // After each engine tick.
    void tick(float t, vm::GameEngine& engine, vm::Runtime& rt) {
        if (!out_) return;
        vm::World& world = engine.world();
        if (engine.level_serial() != serial_) {
            serial_ = engine.level_serial();
            std::fprintf(out_, "{\"t\":%.3f,\"k\":\"level\",\"map\":%s,\"serial\":%d,\"from_save\":%s}\n", t,
                         quote(world.map_name).c_str(), serial_, engine.level_from_save() ? "true" : "false");
            known_.clear();
            states_.clear();
            first_seen_.clear();
            level_start_ = t;
            level_actors_.clear();
            for (vm::Object* a : world.actors) level_actors_.insert(a->name);
        }
        // Music: what is playing, as changes.
        const auto songs = engine.songs_playing();
        const std::multiset<std::string> now(songs.begin(), songs.end());
        for (const auto& s : now)
            if (songs_.count(s) < now.count(s) && !started_this_tick(s)) {
                std::fprintf(out_, "{\"t\":%.3f,\"k\":\"music\",\"op\":\"start\",\"song\":%s}\n", t, quote(s).c_str());
                tick_started_.insert(s);
            }
        for (const auto& s : songs_)
            if (now.count(s) < songs_.count(s) && !stopped_this_tick(s)) {
                std::fprintf(out_, "{\"t\":%.3f,\"k\":\"music\",\"op\":\"stop\",\"song\":%s}\n", t, quote(s).c_str());
                tick_stopped_.insert(s);
            }
        tick_started_.clear();
        tick_stopped_.clear();
        songs_ = now;

        // Spawns, destroys and state changes of the actors worth following.
        std::set<vm::NameId> alive;
        vm::Object* controller = engine.player();
        vm::Object* pawn = controller ? rt.prop(controller, "Pawn").o : nullptr;
        for (vm::Object* a : world.actors) {
            if (rt.prop(a, "bDeleteMe").as_bool()) continue;
            alive.insert(a->name);
            const bool followed = a == pawn || a == controller || watched(a) || is_effect(rt, a);
            if (!followed) continue;
            if (!known_.count(a->name)) {
                known_[a->name] = vm::name_text(a->cls->name);
                first_seen_[a->name] = t;
                if (!level_actors_.count(a->name))
                    std::fprintf(out_, "{\"t\":%.3f,\"k\":\"spawn\",\"actor\":%s,\"class\":%s%s}\n", t,
                                 quote(vm::name_text(a->name)).c_str(), quote(known_[a->name]).c_str(), where(rt, a).c_str());
            }
            const std::string st = a->state ? vm::name_text(a->state->name) : "None";
            auto [it, fresh] = states_.try_emplace(a->name, st);
            if (fresh || it->second != st) {
                it->second = st;
                std::fprintf(out_, "{\"t\":%.3f,\"k\":\"state\",\"actor\":%s,\"class\":%s,\"state\":%s}\n", t,
                             quote(vm::name_text(a->name)).c_str(), quote(vm::name_text(a->cls->name)).c_str(), quote(st).c_str());
            }
            // A watched actor drawn as a skeletal mesh: the height its mesh
            // (reference pose) is drawn over, once, where it is first seen.
            if (watched(a) && rt.prop(a, "DrawType").as_int() == 2 && !mesh_seen_.count(a->name))
                if (vm::Object* m = rt.prop(a, "Mesh").o; m && m->source) {
                    mesh_seen_.insert(a->name);
                    std::string error;
                    if (auto am = scene::build_actor_mesh(rt.packages(), m->source, error)) {
                        const render::Mat4 placed = actor_mesh_transform(rt, a, *am);
                        float lo = 1e30f, hi = -1e30f;
                        for (const auto& part : am->meshes)
                            for (const auto& vx : part.vertices) {
                                const float z = render::transform_point(placed, {vx.position[0], vx.position[1], vx.position[2]})[2];
                                lo = std::min(lo, z);
                                hi = std::max(hi, z);
                            }
                        if (lo <= hi)
                            std::fprintf(out_, "{\"t\":%.3f,\"k\":\"mesh\",\"actor\":%s,\"bottom\":%.1f,\"top\":%.1f}\n", t,
                                         quote(vm::name_text(a->name)).c_str(), lo, hi);
                    }
                }
            // A watched Lumos surface: the opacity it is drawn with, as changes
            // (0 while hidden).
            if (watched(a) && rt.prop(a, "LumosType").as_int() != 0) {
                const float o = rt.prop(a, "bHidden").as_bool() ? 0.0f : std::round(world.lumos_opacity.count(a) ? world.lumos_opacity.at(a) * 100 : 100) / 100;
                auto [ot, ofresh] = opacity_.try_emplace(a->name, o);
                if (ofresh || ot->second != o) {
                    ot->second = o;
                    std::fprintf(out_, "{\"t\":%.3f,\"k\":\"opacity\",\"actor\":%s,\"value\":%.2f}\n", t,
                                 quote(vm::name_text(a->name)).c_str(), o);
                }
            }
        }
        for (auto it = known_.begin(); it != known_.end();) {
            if (alive.count(it->first)) {
                ++it;
                continue;
            }
            const float age = t - first_seen_[it->first];
            std::fprintf(out_, "{\"t\":%.3f,\"k\":\"destroy\",\"actor\":%s,\"class\":%s,\"age\":%.2f}\n", t,
                         quote(vm::name_text(it->first)).c_str(), quote(it->second).c_str(), age);
            states_.erase(it->first);
            first_seen_.erase(it->first);
            it = known_.erase(it);
        }

        if (t + 1e-4f < next_sample_) return;
        next_sample_ = t + every_;
        sample(t, engine, rt, controller, pawn);
    }

private:
    std::FILE* out_ = nullptr;
    std::vector<std::string> watch_;
    float every_ = 0.5f, next_sample_ = 0, level_start_ = 0;
    int serial_ = -1;
    std::multiset<std::string> songs_;
    std::set<std::string> tick_started_, tick_stopped_;
    std::map<vm::NameId, std::string> known_;   // followed actors alive, by name: their class
    std::map<vm::NameId, std::string> states_;
    std::map<vm::NameId, float> opacity_;  // watched Lumos surfaces' drawn opacity  // ... and their state
    std::map<vm::NameId, float> first_seen_;
    std::set<vm::NameId> mesh_seen_;  // watched mesh actors whose drawn height is logged
    std::set<vm::NameId> level_actors_;         // there when the level started

    bool started_this_tick(const std::string& s) const { return tick_started_.count(s) > 0; }
    bool stopped_this_tick(const std::string& s) const { return tick_stopped_.count(s) > 0; }

    bool watched(vm::Object* a) const {
        for (const auto& w : watch_)
            if (iequals(vm::name_text(a->name), w) || iequals(vm::name_text(a->cls->name), w)) return true;
        return false;
    }
    static bool is_a_named(vm::Object* a, const char* cls) {
        for (const vm::Class* c = a->cls; c; c = c->super_class)
            if (iequals(vm::name_text(c->name), cls)) return true;
        return false;
    }
    // The fire texture an emitter draws with, if its texture is one.
    unreal::FireTexture* fire_texture(vm::Runtime& rt, vm::Object* texture) {
        if (!texture || !texture->source) return nullptr;
        auto [it, fresh] = fire_textures_.try_emplace(texture);
        if (fresh) {
            std::string error;
            if (auto m = unreal::resolve_material(rt.packages(), *texture->source.pkg, texture->source.ref, error);
                m && m->texture && unreal::PackageSet::class_of(*m->texture.pkg, m->texture.ref) == "FireTexture")
                it->second = rt.packages().fire_texture(m->texture);
        }
        return it->second.get();
    }
    std::map<vm::Object*, std::shared_ptr<unreal::FireTexture>> fire_textures_;
    static bool is_effect(vm::Runtime&, vm::Object* a) { return is_a_named(a, "Emitter") || is_a_named(a, "Projectile"); }

    static std::string vec(const vm::Value& v) {
        char b[96];
        if (v.elems.size() < 3) return "null";
        std::snprintf(b, sizeof b, "[%.1f,%.1f,%.1f]", v.elems[0].as_float(), v.elems[1].as_float(), v.elems[2].as_float());
        return b;
    }
    static std::string where(vm::Runtime& rt, vm::Object* a) {
        return ",\"at\":" + vec(rt.prop(a, "Location"));
    }

    void sample(float t, vm::GameEngine& engine, vm::Runtime& rt, vm::Object* controller, vm::Object* pawn) {
        vm::World& world = engine.world();
        std::string line;
        char b[256];
        std::snprintf(b, sizeof b, "{\"t\":%.3f,\"k\":\"sample\",\"map\":%s", t, quote(world.map_name).c_str());
        line += b;
        if (pawn) {
            const vm::Value& rot = rt.prop(pawn, "Rotation");
            std::snprintf(b, sizeof b, ",\"pawn\":%s,\"pawn_class\":%s,\"health\":%d,\"physics\":%d,\"yaw\":%d",
                          quote(vm::name_text(pawn->name)).c_str(), quote(vm::name_text(pawn->cls->name)).c_str(),
                          rt.prop(pawn, "Health").as_int(), rt.prop(pawn, "Physics").as_int(),
                          rot.elems.size() > 1 ? static_cast<int>(rot.elems[1].as_int() & 0xFFFF) : 0);
            line += b;
            line += ",\"loc\":" + vec(rt.prop(pawn, "Location")) + ",\"vel\":" + vec(rt.prop(pawn, "Velocity"));
            line += ",\"pawn_state\":" + quote(pawn->state ? vm::name_text(pawn->state->name) : "None");
            if (vm::Object* base = rt.prop(pawn, "Base").o) line += ",\"base\":" + quote(vm::name_text(base->name));
            auto an = world.anims.find(pawn);
            if (an != world.anims.end()) {
                std::snprintf(b, sizeof b, ",\"anim\":%s,\"frame\":%.3f,\"anim_playing\":%s,\"anim_rate\":%.3f",
                              quote(vm::name_text(an->second.sequence)).c_str(), an->second.frame,
                              an->second.playing ? "true" : "false", an->second.rate);
                line += b;
            }
        }
        if (engine.gui().active()) {
            vm::Object* page = engine.gui().controller ? rt.prop(engine.gui().controller, "ActivePage").o : nullptr;
            line += ",\"menu\":" + quote(page ? vm::name_text(page->cls->name) : "open");
        }
        if (controller)
            line += ",\"controller_state\":" + quote(controller->state ? vm::name_text(controller->state->name) : "None");
        const auto v = engine.view();
        if (v.valid) {
            std::snprintf(b, sizeof b, ",\"view\":[%.1f,%.1f,%.1f],\"view_rot\":[%.2f,%.2f],\"fov\":%.2f", v.location[0],
                          v.location[1], v.location[2], v.rotation[0] * 57.2958f, v.rotation[1] * 57.2958f, v.fov);
            line += b;
        }
        line += ",\"songs\":[";
        bool first = true;
        for (const auto& s : songs_) line += (first ? "" : ",") + quote(s), first = false;
        line += "]";
        // Effects: each Emitter actor with particles alive, how many and how
        // long it has been followed; map-placed ones are marked.
        if (world.particles) {
            std::map<vm::Object*, std::size_t> live;
            std::map<vm::Object*, float> reach;  // farthest live particle from the actor
            std::map<vm::Object*, std::array<float, 3>> far_at;  // where that particle is
            std::map<vm::Object*, unreal::FireTexture*> fires;  // effects drawn with a fire texture
            std::map<vm::Object*, std::set<std::string>> blends;  // how its emitters blend
            for (const auto& d : world.particles->draws()) {
                if (!d.actor) continue;
                if (!d.particles.empty()) blends[d.actor].insert(blend_name(d.blend));
                if (auto* f = fire_texture(world.rt, d.texture)) fires[d.actor] = f;
                live[d.actor] += d.particles.size();
                const vm::Value& at = world.prop(d.actor, "Location");
                float far = reach[d.actor];
                for (const auto& p : d.particles) {
                    float d2 = 0;
                    for (std::size_t k = 0; k < 3 && k < at.elems.size(); ++k) {
                        const float dk = p.location[k] - at.elems[k].as_float();
                        d2 += dk * dk;
                    }
                    if (std::sqrt(d2) >= far) {
                        far = std::sqrt(d2);
                        far_at[d.actor] = {p.location[0], p.location[1], p.location[2]};
                    }
                }
                reach[d.actor] = far;
            }
            line += ",\"effects\":[";
            first = true;
            for (const auto& [a, n] : live) {
                if (!n) continue;
                auto fs = first_seen_.find(a->name);
                const float age = fs == first_seen_.end() ? -1 : t - fs->second;
                std::snprintf(b, sizeof b, "%s{\"actor\":%s,\"class\":%s,\"particles\":%zu,\"reach\":%.0f,\"age\":%.1f,\"placed\":%s}",
                              first ? "" : ",", quote(vm::name_text(a->name)).c_str(), quote(vm::name_text(a->cls->name)).c_str(),
                              n, reach[a], age, level_actors_.count(a->name) ? "true" : "false");
                line += b;
                line.pop_back();
                if (auto fa = far_at.find(a); fa != far_at.end()) {
                    std::snprintf(b, sizeof b, ",\"far_at\":[%.0f,%.0f,%.0f]", fa->second[0], fa->second[1], fa->second[2]);
                    line += b;
                }
                line += ",\"blends\":[";
                bool first_blend = true;
                for (const auto& bl : blends[a]) line += (first_blend ? "" : ",") + quote(bl), first_blend = false;
                line += "]}";
                if (auto f = fires.find(a); f != fires.end()) {
                    // How much of its frame is lit, and which frame it is.
                    const auto& px = f->second->rgba();
                    std::size_t lit = 0;
                    for (std::size_t i = 0; i + 3 < px.size(); i += 4) lit += (px[i] | px[i + 1] | px[i + 2]) != 0;
                    line.pop_back();
                    std::snprintf(b, sizeof b, ",\"fire_lit\":%.3f,\"fire_frame\":%llu}",
                                  px.empty() ? 0.0 : static_cast<double>(lit) / static_cast<double>(px.size() / 4),
                                  static_cast<unsigned long long>(f->second->serial()));
                    line += b;
                }
                first = false;
            }
            line += "]";
        }
        line += "}\n";
        std::fputs(line.c_str(), out_);
        std::fflush(out_);
    }

    static std::string blend_name(render::Blend b) {
        switch (b) {
            case render::Blend::Opaque: return "Opaque";
            case render::Blend::Masked: return "Masked";
            case render::Blend::Translucent: return "Translucent";
            case render::Blend::Modulated: return "Modulated";
            case render::Blend::Alpha: return "Alpha";
            case render::Blend::Additive: return "Additive";
            case render::Blend::Darken: return "Darken";
        }
        return "?";
    }

    static std::string quote(const std::string& s) {
        std::string o = "\"";
        for (unsigned char c : s) {
            if (c == '"' || c == '\\') o += '\\', o += static_cast<char>(c);
            else if (c == '\n') o += "\\n";
            else if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                o += b;
            } else o += static_cast<char>(c);
        }
        return o + "\"";
    }
};

}  // namespace lapifors::app
