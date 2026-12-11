#include "vm/world.h"
#include "vm/particles.h"
#include "vm/fluid.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <unordered_map>

#include "platform/text.h"
#include "unreal/bsp_trace.h"
#include "unreal/model.h"
#include "unreal/skeletal.h"
#include "unreal/static_mesh.h"
#include "unreal/terrain.h"
#include "render/types.h"

namespace lapifors::vm {
namespace {
unreal::Vec3 vec_of(const Value& v);
void set_vec(Value& v, const unreal::Vec3& x);
}  // namespace

World::World(Runtime& r) : rt(r) {
    rt.world = this;
    actor_class = rt.find_class("Engine", "Actor");
    particles = std::make_shared<ParticleSystem>(*this);
    fluids = std::make_shared<FluidSystem>(*this);
}

Property* World::find_prop(Class* c, NameId name) {
    auto key = std::make_pair(c, name);
    if (auto it = prop_cache_.find(key); it != prop_cache_.end()) return it->second;
    Property* p = c ? c->find_property(name) : nullptr;
    prop_cache_[key] = p;
    return p;
}

Value& World::prop(Object* o, std::string_view name) { return rt.prop(o, name); }

void World::fill_collision_slots(const Class* cls) {
    static const char* const kNames[] = {"bDeleteMe", "bCollideActors", "bBlockActors", "Location", "CollisionRadius",
                                         "CollisionHeight", "bBlockZeroExtentTraces", "bBlockNonZeroExtentTraces",
                                         "DrawType", "bUseCylinderCollision", "bBlockPlayers",
                                         "StaticMesh", "DrawScale3D", "DrawScale", "Rotation", "CollisionWidth", "CollideType", "Physics"};
    static_assert(std::size(kNames) == std::tuple_size_v<decltype(cls->collision_slots)>);
    for (std::size_t k = 0; k < std::size(kNames); ++k) {
        const Property* p = cls->find_property(intern(kNames[k]));
        cls->collision_slots[k] = static_cast<std::int16_t>(p ? p->slot : -1);
    }
    cls->collision_slots_set = true;
}

void World::begin_play(Object* a) {
    // Kw's game states hide actors that are not part of the current one.
    for (const char* event : {"FilterForCurrentGameState", "PreBeginPlay", "BeginPlay", "PostBeginPlay", "SetInitialState", "PostNetBeginPlay"}) {
        rt.call(a, event, {});
        if (prop(a, "bDeleteMe").as_bool()) break;
    }
}

bool World::load_map(const std::filesystem::path& map, std::string& error, const std::string& options) {
    const unreal::Package* pkg = rt.packages().open(map, error);
    if (!pkg) return false;
    auto lvl = unreal::read_level(*pkg, error);
    if (!lvl) return false;
    map_name = pkg->name_of_package();
    rt.level_package = map_name;
    level_pkg_ = pkg;
    nav_.reset();
    moves_.clear();
    default_volume_ = nullptr;
    zone_watch_.clear();
    moving_anim_.clear();
    landing_wait_.clear();
    {
        std::string merr;
        model = unreal::read_model(*pkg, lvl->model, merr);
    }
    // A level entered again starts from the map, not from how it was left.
    rt.forget_package_objects(*pkg);
    for (auto ref : lvl->actors) {
        if (ref <= 0) continue;
        Object* a = rt.object_for(*pkg, ref);
        if (!a || prop(a, "bDeleteMe").as_bool()) continue;
        actors.push_back(a);
        if (!level && a->cls && iequals(name_text(a->cls->name), "LevelInfo")) level = a;
    }
    // The editor saves its viewport cameras (with their HUDs and replication
    // infos) in the map; the engine drops them when a level loads for play.
    if (Class* camera = rt.find_class("Engine", "Camera")) {
        std::vector<Object*> editor_only;
        for (Object* a : actors)
            if (a->is_a(camera)) {
                editor_only.push_back(a);
                for (const char* part : {"myHUD", "PlayerReplicationInfo"})
                    if (Object* o = prop(a, part).o) editor_only.push_back(o);
            }
        std::erase_if(actors, [&](Object* a) { return std::find(editor_only.begin(), editor_only.end(), a) != editor_only.end(); });
        for (Object* a : editor_only) prop(a, "bDeleteMe") = Value::boolean(true);
    }
    colliders_changed();
    // KW's engine leaves the map's file name in LevelEnterText: the player
    // controller's PreClientTravel keeps it (up to the dot) as the pawn's
    // PreviousLevelName, and the next level picks the SmartStart whose
    // PreviousLevelName matches (so a hub starts you at the door you came
    // through). The maps leave it empty.
    if (level && prop(level, "LevelEnterText").s.empty())
        prop(level, "LevelEnterText") = Value::string(map.filename().string());
    // Controllers and pawns join these lists again as play begins.
    if (level) {
        prop(level, "ControllerList") = Value::object(nullptr);
        prop(level, "PawnList") = Value::object(nullptr);
    }
    for (Object* a : actors) {
        prop(a, "Level") = Value::object(level);
        default_label(a);
    }
    if (Class* volume = rt.find_class("Engine", "Volume"))
        if (Object* dpv = default_physics_volume())
            for (Object* a : actors)
                if (!a->is_a(volume) && a->cls->find_property(intern("PhysicsVolume")) && !prop(a, "PhysicsVolume").o)
                    prop(a, "PhysicsVolume") = Value::object(dpv);
    build_mesh_collision(*pkg, lvl->actors);
    // Every actor's volumes and zone, before play begins (no events).
    zone_watch_stale_ = true;
    start_zones();
    // The persistent world info (game states and such), shared by all levels.
    if (level) {
        if (!world_info) {
            const auto cls_name = rt.config().get("Engine.Engine", "WorldInfo");
            if (Class* wc = cls_name ? rt.find_class(*cls_name) : nullptr) world_info = rt.new_object(wc, nullptr, intern("WorldInfo0"));
        }
        prop(level, "WorldInfo") = Value::object(world_info);
    }
    // The game type: from the level, else the default.
    Class* game_class = nullptr;
    if (level) {
        Value& dg = prop(level, "DefaultGameType");
        if (dg.type == ValueType::String && !dg.s.empty()) game_class = rt.find_class(dg.s);
    }
    if (!game_class) {
        const auto dg = rt.config().get("Engine.Engine", "DefaultGame");
        if (dg) game_class = rt.find_class(*dg);
    }
    if (!game_class) game_class = rt.find_class("HGame", "HGame");
    // As the engine does: until play begins, spawning runs no events; the game
    // is spawned, InitGame runs, then every actor (including any spawned so far)
    // gets its begin-play events in order, then SetInitialState.
    begun_play = false;
    if (game_class) {
        game = spawn(game_class, nullptr, 0, nullptr, nullptr, nullptr);
        if (level) prop(level, "Game") = Value::object(game);
        if (game) rt.call(game, "InitGame", {Value::string(options), Value::string("")});
    }
    // Level.bStartup is set while the map's actors begin play: pawns placed in
    // the map spawn their ControllerClass then (Pawn.PostBeginPlay), the
    // companions' AI controllers among them.
    if (level) prop(level, "bStartup") = Value::boolean(true);
    for (std::size_t i = 0; i < actors.size(); ++i) {
        Object* a = actors[i];
        if (prop(a, "bDeleteMe").as_bool()) continue;
        for (const char* event : {"FilterForCurrentGameState", "PreBeginPlay", "BeginPlay", "PostBeginPlay", "PostNetBeginPlay"}) {
            rt.call(a, event, {});
            if (prop(a, "bDeleteMe").as_bool()) break;
        }
    }
    // AttachTag: an actor placed with one is based on the actor whose Tag
    // matches, from the start (UE2; KW's lock triggers ride their crates).
    for (Object* a : std::vector<Object*>(actors)) {
        if (prop(a, "bDeleteMe").as_bool()) continue;
        const Value& tag = prop(a, "AttachTag");
        if (tag.type != ValueType::Name || !tag.i) continue;
        for (Object* b : actors)
            if (b != a && !prop(b, "bDeleteMe").as_bool() && prop(b, "Tag").i == tag.i) {
                rt.call(a, "SetBase", {Value::object(b)});
                break;
            }
    }
    for (std::size_t i = 0; i < actors.size(); ++i)
        if (!prop(actors[i], "bDeleteMe").as_bool()) rt.call(actors[i], "SetInitialState", {});
    if (level) prop(level, "bStartup") = Value::boolean(false);
    begun_play = true;
    if (level) prop(level, "bBegunPlay") = Value::boolean(true);
    return true;
}

// The level's DefaultPhysicsVolume: one saved in the map, or one made for it.
Object* World::default_physics_volume() {
    // Found once per level (asked for on every move).
    if (default_volume_ && !prop(default_volume_, "bDeleteMe").as_bool()) return default_volume_;
    Class* dpv = rt.find_class("Engine", "DefaultPhysicsVolume");
    if (!dpv) return nullptr;
    for (Object* a : actors)
        if (a->is_a(dpv) && !prop(a, "bDeleteMe").as_bool()) return default_volume_ = a;
    Object* v = default_volume_ = rt.new_object(dpv, level, intern("DefaultPhysicsVolume0"));
    actors.push_back(v);
    colliders_changed();
    prop(v, "Level") = Value::object(level);
    if (begun_play) begin_play(v);
    return v;
}

// An actor's Label (KW's name for finding it: GetActorFromLabel, cutscene
// commands, ambient routes) is its Tag unless the map gives it one. Scripts
// never set it; ambient students' routes name their waypoints by tag.
void World::default_label(Object* a) {
    Value& label = prop(a, "Label");
    if (label.type != ValueType::String || !label.s.empty()) return;
    const NameId tag = prop(a, "Tag").i;
    if (tag > 0) label.s = name_text(tag);
}

Object* World::spawn(Class* cls, Object* owner, NameId tag, const Value* location, const Value* rotation, Object* spawner) {
    if (!cls || (actor_class && !cls->is_a(actor_class))) return nullptr;
    if (cls->class_flags & 0x1) return nullptr;  // abstract
    // Names are never reused (one destroyed leaves the list shorter).
    next_actor_number_ = std::max(next_actor_number_, actors.size());
    Object* a = rt.new_object(cls, level, intern(name_text(cls->name) + std::to_string(next_actor_number_++)));
    actors.push_back(a);
    colliders_changed();
    prop(a, "Level") = Value::object(level);
    prop(a, "Owner") = Value::object(owner);
    if (tag) prop(a, "Tag") = Value::name(tag);
    default_label(a);
    // Unreal's SpawnActor tags every new actor with its class name; Spawn's
    // SpawnTag replaces it (KW cutscenes find a spawned AviforPawn by it).
    if (!tag) prop(a, "Tag") = Value::name(cls->name);
    if (location) assign_location(a, *location);
    else if (spawner) prop(a, "Location") = prop(spawner, "Location");
    // Unreal's SpawnActor fits an actor that collides with the world where it
    // is put (FindSpot): a bean spawned with its bottom under the floor of a
    // chest starts on the floor. Unreal refuses the spawn when there is no
    // spot; here it is left where it was asked for.
    if (begun_play && model && (prop(a, "bCollideWorld").as_bool() || prop(a, "bCollideWhenPlacing").as_bool())) {
        unreal::Vec3 spot = vec_of(prop(a, "Location"));
        if (find_spot(a, spot)) set_vec(prop(a, "Location"), spot);
    }
    if (rotation) prop(a, "Rotation") = *rotation;
    else if (spawner) prop(a, "Rotation") = prop(spawner, "Rotation");
    if (spawner && prop(spawner, "Instigator").o) prop(a, "Instigator") = prop(spawner, "Instigator");
    // Every actor is in a physics volume and a zone from the start (those
    // where it is spawned, with no events).
    if (a->cls->find_property(intern("PhysicsVolume")) && !prop(a, "PhysicsVolume").o && !cls->is_a(rt.find_class("Engine", "Volume")))
        if (Object* v = default_physics_volume()) prop(a, "PhysicsVolume") = Value::object(v);
    note_spawned_volume(a);
    update_zone(a, true);
    zone_watch_stale_ = true;
    // Engine-made parts of some actors: a HUD's movie player.
    if (Property* movie = cls->find_property(intern("Movie")); movie && movie->kind == PropKind::Object && !prop(a, "Movie").o)
        if (Class* mc = rt.find_class("Engine", "Movie")) prop(a, "Movie") = Value::object(rt.new_object(mc, a, intern("Movie")));
    // A spawned Emitter gets its own copies of its class's particle emitters,
    // as UE2's AEmitter makes on spawning: they are not shared with others of
    // the class, which a Kill or a script's change (the spell cursor sets its
    // texture and respawning) would otherwise reach too.
    static Class* emitter_class = rt.find_class("Engine", "Emitter");
    if (emitter_class && cls->is_a(emitter_class))
        for (Value& e : prop(a, "Emitters").elems) {
            if (!e.o || !e.o->outer || !e.o->outer->as_class) continue;
            Object* t = e.o;
            Object* c = rt.new_object(t->cls, a, t->name);
            const Value outer = prop(c, "Outer");
            c->props = t->props;
            prop(c, "Outer") = outer;
            e.o = c;
        }
    rt.call(a, "Spawned", {});
    if (begun_play) begin_play(a);
    if (owner) rt.call(owner, "GainedChild", {Value::object(a)});
    return prop(a, "bDeleteMe").as_bool() ? nullptr : a;
}

void World::assign_location(Object* a, const Value& v) {
    Value& loc = prop(a, "Location");
    if (v.elems.size() == 3) loc = v;
}

bool World::destroy(Object* a) {
    if (!a || prop(a, "bDeleteMe").as_bool()) return true;
    if (prop(a, "bNoDelete").as_bool() || prop(a, "bStatic").as_bool()) return false;
    rt.call(a, "Destroyed", {});
    prop(a, "bDeleteMe") = Value::boolean(true);
    anims.erase(a);
    forget_navigation(a);
    anim_notifies.erase(a);
    std::erase_if(channel_anims, [a](const auto& e) { return e.first.first == a; });
    std::erase_if(channel_blends, [a](const auto& e) { return e.first.first == a; });
    std::erase_if(bone_turns, [a](const auto& e) { return e.first.first == a; });
    speech.erase(a);
    bone_poses_.erase(a);
    finish_anim_waits_.erase(a);
    zone_watch_stale_ = true;
    if (Object* owner = prop(a, "Owner").o) rt.call(owner, "LostChild", {Value::object(a)});
    a->state_frame.reset();
    actors.erase(std::remove(actors.begin(), actors.end(), a), actors.end());
    colliders_changed();
    return true;
}

const std::map<std::string, std::pair<float, float>>& World::sequences(Object* mesh) {
    auto [it, added] = sequences_.emplace(mesh, std::map<std::string, std::pair<float, float>>{});
    if (!added || !mesh || !mesh->source) return it->second;
    const unreal::Package& pkg = *mesh->source.pkg;
    std::string error;
    auto m = unreal::read_skeletal_mesh(pkg, mesh->source.ref, error);
    if (!m || !m->animation) return it->second;
    // The default animation is usually beside the mesh; an import is looked
    // up by name in the same package first, then through the package set.
    unreal::ObjectHandle anim{&pkg, m->animation};
    if (m->animation < 0) {
        const unreal::ObjectRef local = pkg.find_export(pkg.object_name(m->animation), "MeshAnimation");
        anim = local > 0 ? unreal::ObjectHandle{&pkg, local} : rt.packages().resolve(pkg, m->animation);
    }
    if (!anim) return it->second;
    auto a = unreal::read_mesh_animation(*anim.pkg, anim.ref, error);
    if (!a) return it->second;
    for (const auto& seq : a->sequences) {
        it->second[to_lower(seq.name)] = {static_cast<float>(seq.num_frames), seq.rate};
        for (const auto& g : seq.groups) sequence_groups_[mesh][to_lower(seq.name)].push_back(to_lower(g));
    }
    return it->second;
}

// Sequences of an animation set linked to an actor at run time (LinkSkelAnim).
const std::map<std::string, std::pair<float, float>>& World::anim_set_sequences(Object* set) {
    auto [it, added] = anim_sets_.emplace(set, std::map<std::string, std::pair<float, float>>{});
    if (!added || !set || !set->source) return it->second;
    std::string error;
    auto a = unreal::read_mesh_animation(*set->source.pkg, set->source.ref, error);
    if (!a) return it->second;
    for (const auto& seq : a->sequences) {
        it->second[to_lower(seq.name)] = {static_cast<float>(seq.num_frames), seq.rate};
        for (const auto& g : seq.groups) sequence_groups_[set][to_lower(seq.name)].push_back(to_lower(g));
    }
    return it->second;
}

bool World::anim_in_group(Object* actor, int channel, NameId group) {
    const Anim* a = anim(actor, channel);
    if (!a || !a->sequence || !group) return false;
    const std::string seq = to_lower(name_text(a->sequence)), want = to_lower(name_text(group));
    const auto in = [&](Object* owner) {
        auto g = sequence_groups_.find(owner);
        if (g == sequence_groups_.end()) return false;
        auto s = g->second.find(seq);
        return s != g->second.end() && std::find(s->second.begin(), s->second.end(), want) != s->second.end();
    };
    Object* mesh = prop(actor, "Mesh").o;
    sequences(mesh);
    if (in(mesh)) return true;
    if (auto l = linked_anims.find(actor); l != linked_anims.end())
        for (Object* set : l->second) {
            anim_set_sequences(set);
            if (in(set)) return true;
        }
    return false;
}

// A sequence's frames and frames per second, from the actor's mesh or the
// animation sets linked to it.
const std::pair<float, float>* World::find_sequence(Object* actor, NameId sequence) {
    const std::string key = to_lower(name_text(sequence));
    const auto& seqs = sequences(prop(actor, "Mesh").o);
    if (auto it = seqs.find(key); it != seqs.end()) return &it->second;
    if (auto l = linked_anims.find(actor); l != linked_anims.end())
        for (Object* set : l->second) {
            const auto& more = anim_set_sequences(set);
            if (auto it = more.find(key); it != more.end()) return &it->second;
        }
    return nullptr;
}

World::Anim* World::anim(Object* actor, int channel) {
    if (channel == 0) {
        auto it = anims.find(actor);
        return it == anims.end() ? nullptr : &it->second;
    }
    auto it = channel_anims.find({actor, channel});
    return it == channel_anims.end() ? nullptr : &it->second;
}

bool World::play_anim(Object* actor, NameId sequence, float play_rate, bool loop, int channel, float tween) {
    ask_anim_notifys(actor);
    const std::pair<float, float>* found = find_sequence(actor, sequence);
    if (rt.log && rt.trace.count(intern("play_anim")))
        rt.log("play_anim " + rt.describe(Value::object(actor)) + " " + name_text(sequence) + (loop ? " loop" : "") +
               " channel " + std::to_string(channel) + " rate " + std::to_string(play_rate) + (found ? "" : " (not found)"));
    Anim& a = channel == 0 ? anims[actor] : channel_anims[{actor, channel}];
    if (!found) {
        // A sequence Lapifors cannot find (it may live in an animation set
        // linked at run time) plays as if it took no time, so scripts that
        // wait for its end go on.
        a.sequence = sequence;
        a.frame = 0;
        a.rate = 1e6f;
        a.looping = false;
        a.playing = !loop;
        a.tween = 0;
        return true;
    }
    const auto [frames, fps] = *found;
    if (loop && a.playing && a.looping && a.sequence == sequence) {
        // LoopAnim on the running loop only changes its speed.
    } else {
        a.frame = 0;
        // A tween blends from the current pose into the first frame before
        // the sequence plays (Unreal starts the channel's frame below 0).
        a.tween = std::max(0.0f, tween);
    }
    a.sequence = sequence;
    if (play_rate == 0 && !loop) {
        // PlayAnim at rate 0 holds the first frame: the head-look controller
        // poses the neck channel with the face's rest shape this way.
        a.frame = 0;
        a.rate = 0;
        a.looping = false;
        a.playing = false;
        a.tween = 0;
        return true;
    }
    a.rate = frames > 0 ? (play_rate > 0 ? play_rate : 1.0f) * fps / frames : 0;
    a.looping = loop;
    a.playing = true;
    return true;
}

float World::sequence_frames(Object* mesh, NameId sequence) {
    const auto& seqs = sequences(mesh);
    auto it = seqs.find(to_lower(name_text(sequence)));
    return it == seqs.end() ? 0.0f : it->second.first;
}

void World::tween_anim(Object* actor, NameId sequence, float time, int channel) {
    Anim& a = channel == 0 ? anims[actor] : channel_anims[{actor, channel}];
    a.sequence = sequence;
    a.frame = 0;
    a.rate = 0;
    a.looping = false;
    a.tween = std::max(0.0f, time);
    a.playing = a.tween > 0;
}

void World::finish_anim(Object* actor, int channel) {
    Anim* a = anim(actor, channel);
    if (!a || !a->playing) return;
    a->looping = false;  // a loop ends at the end of this pass
    const float left = anim_time_left(actor, channel);
    if (left <= 0) return;
    actor->sleep_until = rt.time + left;
    finish_anim_waits_[actor] = channel;
}

float World::anim_time_left(Object* actor, int channel) const {
    const Anim* a = nullptr;
    if (channel == 0) {
        if (auto it = anims.find(actor); it != anims.end()) a = &it->second;
    } else if (auto it = channel_anims.find({actor, channel}); it != channel_anims.end()) {
        a = &it->second;
    }
    if (!a || !a->playing || a->looping) return 0;
    if (a->rate <= 0) return a->tween;
    return a->tween + (1 - a->frame) / a->rate;
}

void World::ask_anim_notifys(Object* actor) {
    if (!actor || !notifies_asked_.insert(actor).second) return;
    // The notify objects the actor's class lists, then the ones it adds.
    const std::vector<Value> list = prop(actor, "AnimNotifys").elems;
    for (const Value& v : list) add_notify_object(actor, v.o);
    rt.call(actor, "AddAnimNotifys", {});
}

// An AnimNotify fires at its AnimName's frame (or at Time, without a frame).
void World::add_notify_object(Object* actor, Object* n) {
    if (!n) return;
    AnimNotifyEntry e;
    e.object = n;
    e.sequence = prop(n, "AnimName").i;
    const float frame = prop(n, "frame").as_float();
    e.frame = frame > 0 ? frame : -1;
    e.time = prop(n, "Time").as_float();
    if (e.sequence) add_anim_notify(actor, e);
}

// Where through its sequence (0..1) a notify fires.
float World::notify_fraction(Object* actor, const AnimNotifyEntry& e) {
    if (e.frame < 0) return e.time;
    const std::pair<float, float>* seq = find_sequence(actor, e.sequence);
    if (!seq || seq->first <= 0) return 1;  // unknown length: at the end
    return std::clamp(e.frame / seq->first, 0.0f, 1.0f);
}

void World::fire_anim_notify(Object* actor, const AnimNotifyEntry& e) {
    if (prop(actor, "bDeleteMe").as_bool()) return;
    if (e.event) {
        rt.call(actor, name_text(e.event), {});
        return;
    }
    Object* n = e.object;
    if (!n || !n->cls) return;
    const std::string& cls = name_text(n->cls->name);
    if (iequals(cls, "AnimNotify_Sound")) {
        // UAnimNotify_Sound::Notify (KW Engine.dll 0x104e9440) hands the
        // sound straight to the audio device at the owner's location: its
        // Volume as it is, its Radius (0: GAudioDefaultRadius), pitch 1 and
        // no flags, so always a 3D sound.
        if (!rt.play_sound || !prop(n, "Sound").o) return;
        SoundRequest q;
        q.actor = actor;
        q.sound = prop(n, "Sound").o;
        q.slot = 0;
        q.volume = prop(n, "Volume").as_float();
        q.radius = static_cast<float>(prop(n, "Radius").as_int());
        q.pitch = 1;
        rt.play_sound(q);
    } else if (iequals(cls, "AnimNotify_Script")) {
        if (const NameId fn = prop(n, "NotifyName").i) rt.call(actor, name_text(fn), {});
    } else {
        // AnimNotify_Scripted and its subclasses (AnimNotify_KWSound...).
        rt.call(n, "Notify", {Value::object(actor)});
    }
}

void World::start_speech(Object* actor, Object* sound) {
    auto [it, fresh] = lip_syncs.try_emplace(sound);
    if (fresh && sound->source) {
        std::string error;
        if (auto snd = unreal::read_sound(*sound->source.pkg, sound->source.ref, error))
            if (auto lip = unreal::read_lip_sync(*snd)) it->second = std::make_shared<unreal::LipSync>(std::move(*lip));
    }
    if (it->second) speech[actor] = Speech{sound, it->second, 0};
}

void World::tick_anims(float dt) {
    std::vector<std::pair<Object*, int>> ended;
    std::vector<std::pair<Object*, AnimNotifyEntry>> fired;
    // Notifies on the sequence whose fraction lies in (from, to].
    const auto passed = [&](Object* actor, NameId sequence, float from, float to) {
        auto it = anim_notifies.find(actor);
        if (it == anim_notifies.end()) return;
        for (const AnimNotifyEntry& e : it->second) {
            if (e.sequence != sequence) continue;
            const float f = notify_fraction(actor, e);
            if (f > from && f <= to) fired.emplace_back(actor, e);
        }
    };
    const auto advance = [&](Object* actor, int channel, Anim& a) {
        if (!a.playing) return;
        float step = dt;
        if (a.tween > 0) {
            // Blending in: the sequence starts once the tween is over (a
            // TweenAnim, with no rate, ends there).
            if (a.tween > step) {
                a.tween -= step;
                return;
            }
            step -= a.tween;
            a.tween = 0;
            if (a.rate <= 0) {
                a.playing = false;
                ended.emplace_back(actor, channel);
                return;
            }
        }
        const float from = a.frame;
        a.frame += a.rate * step;
        if (a.frame < 1) {
            passed(actor, a.sequence, from == 0 ? -1.0f : from, a.frame);
            return;
        }
        passed(actor, a.sequence, from == 0 ? -1.0f : from, 1);
        if (a.looping) {
            a.frame -= std::floor(a.frame);
            passed(actor, a.sequence, -1.0f, a.frame);
        } else {
            a.frame = 1;
            a.playing = false;
            ended.emplace_back(actor, channel);
        }
    };
    for (auto& [actor, a] : anims) advance(actor, 0, a);
    for (auto& [key, a] : channel_anims) advance(key.first, key.second, a);
    for (auto it = speech.begin(); it != speech.end();) {
        it->second.time += dt;
        const auto& lip = *it->second.lip;
        if (it->second.time * static_cast<float>(lip.fps) > static_cast<float>(lip.frames() + lip.first_frame)) it = speech.erase(it);
        else ++it;
    }
    for (auto& [key, b] : channel_blends) {
        if (b.rate == 0) continue;
        const float step = b.rate * dt;
        if (std::fabs(b.target - b.alpha) <= std::fabs(step)) {
            b.alpha = b.target;
            b.rate = 0;
        } else {
            b.alpha += step;
        }
    }
    // FinishAnim waits follow the channel: a new animation started on it
    // meanwhile is waited for too; the wait ends when the channel stops (or
    // the state code was sent elsewhere, which clears its sleep).
    for (auto it = finish_anim_waits_.begin(); it != finish_anim_waits_.end();) {
        Object* actor = it->first;
        if (actor->sleep_until <= rt.time || prop(actor, "bDeleteMe").as_bool()) {
            it = finish_anim_waits_.erase(it);
            continue;
        }
        const float left = anim_time_left(actor, it->second);
        actor->sleep_until = left > 0 ? rt.time + left : 0;
        if (left > 0) ++it;
        else it = finish_anim_waits_.erase(it);
    }
    // After the loops: handlers can start animations or add notifies.
    for (const auto& [actor, e] : fired) fire_anim_notify(actor, e);
    // AnimEnd names the channel that finished. A pawn's goes to its
    // controller when that controller runs its animations (bControlAnimations:
    // cutscene controllers wait on it there), else to the pawn (casting ends
    // in the pawn's AnimEnd).
    for (const auto& [actor, channel] : ended) {
        if (prop(actor, "bDeleteMe").as_bool()) continue;
        Object* controller = prop(actor, "Controller").o;
        if (controller && !prop(controller, "bDeleteMe").as_bool() && prop(controller, "bControlAnimations").as_bool())
            rt.call(controller, "AnimEnd", {Value::integer(channel)});
        else
            rt.call(actor, "AnimEnd", {Value::integer(channel)});
    }
}

namespace {

constexpr std::uint8_t kPhysWalking = 1, kPhysFalling = 2;
constexpr float kDefaultGravity = -950.0f;  // PhysicsVolume's default Gravity.Z
constexpr float kFloorGap = 2.15f;
constexpr float kMaxStepHeight = 35.0f;     // as Unreal's walking code
constexpr float kMinFloorZ = 0.7f;          // steeper than this is a wall
constexpr float kMaxAiDrop = 100.0f;        // the furthest an AI-steered pawn steps down

unreal::Vec3 vec_of(const Value& v) {
    unreal::Vec3 out{};
    for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
    return out;
}

void set_vec(Value& v, const unreal::Vec3& x) {
    if (v.elems.size() < 3) return;
    for (std::size_t i = 0; i < 3; ++i) v.elems[i] = Value::flt(x[i]);
}

}  // namespace

// Blocking static mesh actors and terrain, as triangles for traces.
void World::build_mesh_collision(const unreal::Package& pkg, const std::vector<unreal::ObjectRef>& refs) {
    mesh_collision = unreal::TriangleCollision{};
    collision_owners_.clear();
    collision_owner_volume_.clear();
    collision_owner_gone_.clear();
    collision_materials_.clear();
    constexpr float kRotToRad = 2.0f * 3.14159265f / 65536.0f;
    for (auto ref : refs) {
        if (ref <= 0) continue;
        const auto& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
        if (!iequals(pkg.export_class(e), "TerrainInfo")) continue;
        std::string error;
        auto t = unreal::read_terrain(rt.packages(), pkg, ref, error);
        if (!t) continue;
        for (int y = 0; y + 1 < t->height; ++y)
            for (int x = 0; x + 1 < t->width; ++x) {
                if (!t->quad_visible(x, y)) continue;
                const auto a = t->vertex(x, y), b = t->vertex(x + 1, y), c = t->vertex(x + 1, y + 1), d = t->vertex(x, y + 1);
                if (t->quad_turned(x, y)) {
                    mesh_collision.add(a, b, d);
                    mesh_collision.add(b, c, d);
                } else {
                    mesh_collision.add(a, b, c);
                    mesh_collision.add(a, c, d);
                }
            }
    }
    std::map<const Object*, std::optional<unreal::StaticMesh>> meshes;
    for (Object* a : actors) {
        if (is_mover(a)) continue;  // movers collide where they are now (mover.cpp)
        Object* mesh = prop(a, "StaticMesh").o;
        if (!mesh || !mesh->source) continue;
        if (prop(a, "DrawType").as_int() != 8) continue;  // DT_StaticMesh
        if (!prop(a, "bCollideActors").as_bool() || !(prop(a, "bBlockActors").as_bool() || prop(a, "bBlockPlayers").as_bool()))
            continue;
        auto [it, fresh] = meshes.try_emplace(mesh);
        if (fresh) {
            std::string error;
            it->second = unreal::read_static_mesh(*mesh->source.pkg, mesh->source.ref, error);
        }
        if (!it->second) continue;
        const unreal::StaticMesh& m = *it->second;
        collision_owners_.push_back(a);
        const std::uint32_t owner = static_cast<std::uint32_t>(collision_owners_.size());
        const float scale = prop(a, "DrawScale").as_float();
        std::array<float, 3> scale3 = vec_of(prop(a, "DrawScale3D"));
        for (float& v : scale3) v *= scale;
        const Value& r = prop(a, "Rotation");
        std::array<float, 3> rot{};
        for (std::size_t i = 0; i < 3 && i < r.elems.size(); ++i) rot[i] = static_cast<float>(r.elems[i].as_int()) * kRotToRad;
        const render::Mat4 t = render::unreal_transform(vec_of(prop(a, "Location")), rot, scale3);
        for (std::size_t si = 0; si < m.sections.size(); ++si) {
            const auto& sec = m.sections[si];
            // The section's material, for what the surface is made of (footsteps).
            std::uint32_t tag = 0;
            if (si < m.materials.size() && m.materials[si])
                if (Object* mat = rt.object_for(*mesh->source.pkg, m.materials[si])) {
                    collision_materials_.push_back(mat);
                    tag = static_cast<std::uint32_t>(collision_materials_.size());
                }
            for (std::size_t k = 0; k < sec.num_primitives; ++k) {
                std::array<std::size_t, 3> idx{};
                if (sec.is_strip) {
                    const std::size_t base = sec.first_index + k;
                    if (base + 2 >= m.indices.size()) break;
                    idx = {m.indices[base], m.indices[base + 1], m.indices[base + 2]};
                } else {
                    const std::size_t base = sec.first_index + 3 * k;
                    if (base + 2 >= m.indices.size()) break;
                    idx = {m.indices[base], m.indices[base + 1], m.indices[base + 2]};
                }
                if (idx[0] >= m.vertices.size() || idx[1] >= m.vertices.size() || idx[2] >= m.vertices.size()) continue;
                mesh_collision.add(render::transform_point(t, m.vertices[idx[0]].position),
                                   render::transform_point(t, m.vertices[idx[1]].position),
                                   render::transform_point(t, m.vertices[idx[2]].position), tag, owner);
            }
        }
    }
    // Blocking volumes: their brush's polygons (local to the brush, about its
    // PrePivot), turned and placed like the actor.
    Class* blocking = rt.find_class("Engine", "BlockingVolume");
    for (Object* a : actors) {
        if (!blocking || !a->is_a(blocking)) continue;
        if (!prop(a, "bCollideActors").as_bool() || !(prop(a, "bBlockActors").as_bool() || prop(a, "bBlockPlayers").as_bool()))
            continue;
        Object* brush = prop(a, "Brush").o;
        if (!brush || !brush->source) continue;
        std::string error;
        auto bm = unreal::read_model(*brush->source.pkg, brush->source.ref, error);
        if (!bm) continue;
        collision_owners_.push_back(a);
        const std::uint32_t owner = static_cast<std::uint32_t>(collision_owners_.size());
        const Value& r = prop(a, "Rotation");
        std::array<float, 3> rot{};
        for (std::size_t i = 0; i < 3 && i < r.elems.size(); ++i) rot[i] = static_cast<float>(r.elems[i].as_int()) * kRotToRad;
        const render::Mat4 t = render::unreal_transform(vec_of(prop(a, "Location")), rot, {1, 1, 1});
        const unreal::Vec3 pivot = vec_of(prop(a, "PrePivot"));
        auto place = [&](const unreal::Vec3& p) {
            return render::transform_point(t, {p[0] - pivot[0], p[1] - pivot[1], p[2] - pivot[2]});
        };
        for (const auto& n : bm->nodes) {
            if (n.num_vertices < 3) continue;
            std::vector<unreal::Vec3> poly;
            for (int k = 0; k < n.num_vertices; ++k) {
                const std::size_t vi = static_cast<std::size_t>(n.vert_pool + k);
                if (vi >= bm->verts.size()) break;
                const std::size_t pi = static_cast<std::size_t>(bm->verts[vi].point);
                if (pi >= bm->points.size()) break;
                poly.push_back(place(bm->points[pi]));
            }
            for (std::size_t k = 2; k < poly.size(); ++k) mesh_collision.add(poly[0], poly[k - 1], poly[k], 0, owner);
        }
    }
    mesh_collision.build();
    if (std::getenv("LAPIFORS_PHYS_LOG")) std::fprintf(stderr, "phys: %zu collision triangles\n", mesh_collision.size());
}

// The material a trace hit: a static mesh section's, or the BSP surface's.
Object* World::hit_material(const unreal::BspHit& hit) {
    if (hit.tag > 0 && hit.tag <= collision_materials_.size()) return collision_materials_[hit.tag - 1];
    if (hit.node < 0 || !model || !level_pkg_ || static_cast<std::size_t>(hit.node) >= model->nodes.size()) return nullptr;
    const std::int32_t surf = model->nodes[static_cast<std::size_t>(hit.node)].surf;
    if (surf < 0 || static_cast<std::size_t>(surf) >= model->surfs.size()) return nullptr;
    const unreal::ObjectRef ref = model->surfs[static_cast<std::size_t>(surf)].material;
    return ref ? rt.object_for(*level_pkg_, ref) : nullptr;
}

std::optional<unreal::BspHit> World::trace_level(const unreal::Vec3& start, const unreal::Vec3& end) const {
    std::optional<unreal::BspHit> hit;
    if (model) hit = unreal::bsp_line_trace(*model, start, end, polygon_traces_);
    // Static meshes and blocking volumes stop blocking when a script turns
    // their collision off or destroys them.
    auto gone = [this](std::uint32_t owner) {
        if (owner == 0) return false;
        if (owner <= collision_owner_gone_.size()) {
            const char g = collision_owner_gone_[owner - 1];
            if ((g & 1) || (mover_kind_ == 1 && (g & 2)) || (mover_kind_ == 2 && (g & 4))) return true;
        }
        return skip_volumes_ && owner <= collision_owner_volume_.size() && collision_owner_volume_[owner - 1];
    };
    if (auto m = mesh_collision.line_trace(start, end, gone); m && (!hit || m->time < hit->time)) hit = m;
    return hit;
}


// Walking and falling against the level's BSP, for actors that collide with
// the world: a simplified version of Unreal's physWalking and physFalling
// (the actor is a point at the middle of its collision cylinder; traces
// from it find floors and walls).
// LAPIFORS_PHYS_LOG: the player's moves, or those of actors whose name has
// the variable's text (LAPIFORS_PHYS_LOG=Jellybean).
bool World::phys_logged(Object* a) {
    static const char* want = std::getenv("LAPIFORS_PHYS_LOG");
    if (!want) return false;
    if (controlled_by_player(a)) return true;
    return *want && std::string(name_text(a->name)).find(want) != std::string::npos;
}

void World::walk_or_fall(Object* a, float dt) {
    const std::uint8_t physics = static_cast<std::uint8_t>(prop(a, "Physics").as_int());
    const float height = std::max(1.0f, prop(a, "CollisionHeight").as_float());
    const float radius = std::max(1.0f, prop(a, "CollisionRadius").as_float());
    unreal::Vec3 loc = vec_of(prop(a, "Location"));
    // A walking or falling actor's traces count only the surfaces they cross,
    // not solid space they start in: the level's tree calls some openings
    // solid (the doorways between the train's carriages, entered through a
    // plane with no polygon), and actors walk through them.
    struct PolygonMode {
        bool& flag;
        ~PolygonMode() { flag = false; }
    } polygon_mode{polygon_traces_};
    static const bool no_through = std::getenv("LAPIFORS_NO_THROUGH") != nullptr;
    polygon_traces_ = !no_through;
    // Unreal's MoveActor checks volumes (blocking volumes) only for actors
    // that collide with actors; the world (level, static meshes, movers)
    // blocks every actor that collides with the world.
    struct VolumeMode {
        bool& flag;
        bool old;
        ~VolumeMode() { flag = old; }
    } volume_mode{skip_volumes_, skip_volumes_};
    skip_volumes_ = !prop(a, "bCollideActors").as_bool();
    // Unreal's IsBlockedBy: world geometry (static meshes, blocking volumes)
    // blocks a player's pawn by its bBlockPlayers and anything else by its
    // bBlockActors (a KWBlockingVolume can keep only NPCs to their paths).
    struct KindMode {
        int& kind;
        int old;
        ~KindMode() { kind = old; }
    } kind_mode{mover_kind_, mover_kind_};
    mover_kind_ = controlled_by_player(a) ? 1 : 2;
    unreal::Vec3 vel = vec_of(prop(a, "Velocity"));
    const unreal::Vec3 old_vel = vel;
    if (physics == kPhysWalking) {
        // Unreal's calcVelocity for walking: Acceleration (set by the
        // controller, bounded to AccelRate) pushes the velocity, which bends
        // toward the acceleration's direction by the volume's GroundFriction
        // and is capped at GroundSpeed x DesiredSpeed (x WalkingPct when
        // walking). With no acceleration the pawn brakes by twice the
        // friction per second (KW's bUseAccelRateForWalkingBrake brakes by
        // AccelRate instead).
        unreal::Vec3 acc = vec_of(prop(a, "Acceleration"));
        acc[2] = 0;
        float acc_len = std::sqrt(acc[0] * acc[0] + acc[1] * acc[1]);
        const float accel_rate = std::max(0.0f, prop(a, "AccelRate").as_float());
        if (acc_len > accel_rate && acc_len > 0) {
            acc[0] *= accel_rate / acc_len;
            acc[1] *= accel_rate / acc_len;
            acc_len = accel_rate;
        }
        float max_speed = prop(a, "GroundSpeed").as_float();
        const float desired = prop(a, "DesiredSpeed").as_float();
        if (desired > 0) max_speed *= desired;
        if (prop(a, "bIsWalking").as_bool()) {
            const float pct = prop(a, "WalkingPct").as_float();
            if (pct > 0) max_speed *= pct;
        }
        float friction = 8.0f;
        if (Object* volume = prop(a, "PhysicsVolume").o) {
            const float f = prop(volume, "GroundFriction").as_float();
            if (f > 0) friction = f;
        }
        vel[2] = 0;
        if (acc_len < 0.01f) {
            const unreal::Vec3 old = vel;
            if (prop(a, "bUseAccelRateForWalkingBrake").as_bool()) {
                const float sp = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1]);
                const float k = sp > 0 ? std::max(0.0f, sp - accel_rate * dt) / sp : 0.0f;
                vel[0] *= k;
                vel[1] *= k;
            } else {
                vel[0] -= 2.0f * vel[0] * dt * friction;
                vel[1] -= 2.0f * vel[1] * dt * friction;
            }
            if (old[0] * vel[0] + old[1] * vel[1] <= 0) vel = {0, 0, 0};
        } else {
            const float sp = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1]);
            const float k = std::min(1.0f, dt * friction);
            vel[0] -= (vel[0] - acc[0] / acc_len * sp) * k;
            vel[1] -= (vel[1] - acc[1] / acc_len * sp) * k;
            vel[0] += acc[0] * dt;
            vel[1] += acc[1] * dt;
        }
        const float sp = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1]);
        if (sp > max_speed && sp > 0) {
            vel[0] *= max_speed / sp;
            vel[1] *= max_speed / sp;
        }
        vel[2] = 0;
    } else {
        // Gravity from the actor's physics volume, plus any steady push a
        // script gives it (ConstantAcceleration: Carpe Retractum's pull).
        float gravity = kDefaultGravity;
        if (Object* volume = prop(a, "PhysicsVolume").o) {
            const unreal::Vec3 g = vec_of(prop(volume, "Gravity"));
            if (g[2] != 0) gravity = g[2];
        }
        const unreal::Vec3 push = vec_of(prop(a, "ConstantAcceleration"));
        vel[0] += push[0] * dt;
        vel[1] += push[1] * dt;
        // Air control, as Unreal's physFalling: a pawn's Acceleration, cut to
        // AccelRate x AirControl, steers it in the air, up to AirSpeed (a
        // jump against a ledge keeps pressing into it, and can mount it).
        static Class* pawn_class = rt.find_class("Engine", "Pawn");
        if (pawn_class && a->is_a(pawn_class)) {
            const unreal::Vec3 acc = vec_of(prop(a, "Acceleration"));
            const float acc_len = std::sqrt(acc[0] * acc[0] + acc[1] * acc[1]);
            const float max_acc = prop(a, "AccelRate").as_float() * prop(a, "AirControl").as_float();
            if (acc_len > 0.01f && max_acc > 0) {
                const float before = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1]);
                const float k = std::min(acc_len, max_acc) / acc_len * dt;
                vel[0] += acc[0] * k;
                vel[1] += acc[1] * k;
                const float after = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1]);
                const float limit = std::max(before, prop(a, "AirSpeed").as_float());
                if (after > limit && after > 0) {
                    vel[0] *= limit / after;
                    vel[1] *= limit / after;
                }
            }
        }
        vel[2] += (gravity + push[2]) * dt;
    }
    modify_velocity(a, dt, old_vel, loc, vel);
    // Move, stopping short of walls and sliding along them.
    unreal::Vec3 target{loc[0] + vel[0] * dt, loc[1] + vel[1] * dt, loc[2] + vel[2] * dt};
    if (physics == kPhysWalking) target[2] = loc[2];
    const unreal::Vec3 dir{target[0] - loc[0], target[1] - loc[1], 0};
    const float dir_len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1]);
    // Probe at several heights of the cylinder: its middle, near its top,
    // and just above a step from its bottom (lower things are stepped onto).
    // A single probe at one height can run along a ledge exactly at that
    // height and miss it.
    const float low = physics == kPhysWalking ? -(height - kMaxStepHeight - 1.0f) : -height * 0.9f;
    const float levels[3] = {0.0f, std::min(0.0f, low), height * 0.8f};
    Object* wall_actor = nullptr;  // a mover in the way, if it is one
    std::uint32_t wall_owner = 0;  // the static mesh or volume in the way, if it is one
    std::int32_t wall_node = -1;    // the BSP node in the way, if it is one
    float wall_z = 0;               // the height it was met at
    auto blocked = [&](const unreal::Vec3& to, float& time, unreal::Vec3& normal) {
        const float dx = to[0] - loc[0], dy = to[1] - loc[1];
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 0.001f) return false;
        bool any = false;
        time = 2;
        wall_actor = nullptr;
        wall_owner = 0;
        for (float dz : levels) {
            const unreal::Vec3 from{loc[0], loc[1], loc[2] + dz};
            const unreal::Vec3 end{to[0] + dx / len * radius, to[1] + dy / len * radius, loc[2] + dz};
            Object* who = nullptr;
            if (auto h = trace(from, end, &who); h && std::fabs(h->normal[2]) < kMinFloorZ && h->time < time) {
                wall_owner = h->owner;
                wall_node = h->node;
                wall_z = h->location[2];
                time = h->time;
                normal = h->normal;
                wall_actor = who;
                any = true;
            }
        }
        return any;
    };
    if (dir_len > 0.001f) {
        float wall_time = 2;
        unreal::Vec3 n{};
        if (blocked(target, wall_time, n)) {
            // Walking into a mover bumps it (a door opens).
            if (wall_actor) note_mover_contact(a, wall_actor);
            if (phys_logged(a))
                std::fprintf(stderr, "phys: %s meets a wall at (%.0f %.0f %.0f), normal (%.2f %.2f %.2f)%s%s\n", rt.describe(Value::object(a)).c_str(), loc[0], loc[1],
                             loc[2], n[0], n[1], n[2], wall_owner && wall_owner <= collision_owners_.size() ? " of " : "",
                             wall_owner && wall_owner <= collision_owners_.size()
                                 ? rt.describe(Value::object(collision_owners_[wall_owner - 1])).c_str()
                                 : "");
            if (phys_logged(a) && model && wall_node >= 0 &&
                static_cast<std::size_t>(wall_node) < model->nodes.size()) {
                const auto& nd = model->nodes[static_cast<std::size_t>(wall_node)];
                const std::uint32_t pf = nd.surf >= 0 && static_cast<std::size_t>(nd.surf) < model->surfs.size()
                                             ? model->surfs[static_cast<std::size_t>(nd.surf)].poly_flags
                                             : 0;
                std::string what;
                if (nd.surf >= 0 && static_cast<std::size_t>(nd.surf) < model->surfs.size() && level_pkg_) {
                    const auto& sf = model->surfs[static_cast<std::size_t>(nd.surf)];
                    if (sf.material) what += " material " + level_pkg_->object_path(sf.material);
                    if (sf.actor) what += " brush " + level_pkg_->object_path(sf.actor);
                }
                std::fprintf(stderr, "phys:   BSP node %d at z %.0f flags 0x%02x surf %d poly flags 0x%08x plane %.2f %.2f %.2f %.1f%s\n", wall_node, wall_z,
                             nd.flags, nd.surf, pf, nd.plane[0], nd.plane[1], nd.plane[2], nd.plane[3], what.c_str());
            }
            // Remove the part of the move into the wall (in the horizontal plane).
            float nx = n[0], ny = n[1];
            const float nl = std::sqrt(nx * nx + ny * ny);
            if (nl > 0.001f) {
                nx /= nl;
                ny /= nl;
            }
            const float into = (target[0] - loc[0]) * nx + (target[1] - loc[1]) * ny;
            if (into < 0) {
                target[0] -= nx * into;
                target[1] -= ny * into;
                // Unreal's processHitWall: the controller's NotifyHitWall,
                // else the actor's HitWall (a fire crab bounces off).
                Value hit_normal = prop(a, "Location");
                set_vec(hit_normal, n);
                Object* wall = wall_actor ? wall_actor
                               : wall_owner && wall_owner <= collision_owners_.size() ? collision_owners_[wall_owner - 1]
                                                                                       : prop(a, "Level").o;
                // KW's mounting: a walking or jumping pawn pushing into a
                // ledge it can climb (Pawn.MaxMountHeight) gets the Mount event.
                if (try_mount(a, n, wall)) return;
                const unreal::Vec3 vel_before = vec_of(prop(a, "Velocity"));
                const unreal::Vec3 loc_before = vec_of(prop(a, "Location"));
                notify_hit_wall(a, hit_normal, wall);
                if (prop(a, "bDeleteMe").as_bool()) return;
                // A handler that set the actor's velocity or place has the last word this tick.
                if (vec_of(prop(a, "Velocity")) != vel_before || vec_of(prop(a, "Location")) != loc_before) return;
            }
            const float vin = vel[0] * nx + vel[1] * ny;
            if (vin < 0) {
                vel[0] -= nx * vin;
                vel[1] -= ny * vin;
            }
            // The slide itself must not run into another wall (corners).
            float t2 = 2;
            unreal::Vec3 n2{};
            if (blocked(target, t2, n2)) target = {loc[0], loc[1], target[2]};
        }
        // Never end a move with the cylinder's centre inside solid space (the
        // tree can call an opening solid where the level has no polygon, as in
        // some doorways: only a surface actually crossed counts).
        if (unreal::bsp_point_solid(*model, {target[0], target[1], loc[2]}) &&
            !unreal::bsp_point_solid(*model, {loc[0], loc[1], loc[2]}) &&
            unreal::bsp_line_trace(*model, {loc[0], loc[1], loc[2]}, {target[0], target[1], loc[2]}))
            target = {loc[0], loc[1], target[2]};
    }
    // Blocking actors stop the move where the cylinders meet, and the rest
    // of the move slides along the one met (Unreal's MoveActor sweeps the
    // cylinder; a blocking hit ends the move, then the walker slides). Both
    // get Bump, once per contact. Nobody is pushed sideways: a push could
    // put a pawn inside furniture it could not leave.
    if (prop(a, "bBlockActors").as_bool()) {
        struct Blocker {
            unreal::Vec3 at;
            float r;
            Object* o;
        };
        std::vector<Blocker> blockers;
        // Both sweeps below stay within the move's length of `loc`: an actor
        // further off than that (plus both radii) cannot block it.
        const float reach = std::sqrt((target[0] - loc[0]) * (target[0] - loc[0]) + (target[1] - loc[1]) * (target[1] - loc[1])) +
                            radius + 1;
        const std::vector<Object*>& all = colliders();
        for (std::uint32_t i : colliders_near(loc[0] - reach, loc[1] - reach, loc[0] + reach, loc[1] + reach)) {
            Object* o = all[i];
            if (o == a) continue;
            const CollisionProps c = collision_props(o);
            if (c.b(c.DeleteMe) || !c.b(c.CollideActors) || !c.b(c.BlockActors)) continue;
            const Value* where = c.v(c.Location);
            const unreal::Vec3 ol = where ? vec_of(*where) : unreal::Vec3{};
            const float ox = ol[0] - loc[0], oy = ol[1] - loc[1];
            const float near = reach + c.f(c.Radius);
            if (ox * ox + oy * oy > near * near) continue;
            if (!collides_as_cylinder(o)) continue;
            const float h = height + c.f(c.Height);
            if (std::fabs(target[2] - cylinder_drop(rt, a) - ol[2] + cylinder_drop(rt, o)) >= h) continue;
            blockers.push_back({ol, radius + c.f(c.Radius), o});
        }
        // Where a 2D move from `from` by `d` first enters a blocker (0..1),
        // or 2 when it does not; one already overlapped only blocks moves
        // that go further in.
        const auto sweep = [&](const unreal::Vec3& from, float dx, float dy, unreal::Vec3& normal, Object*& who) {
            float best = 2;
            for (const Blocker& b : blockers) {
                const float fx = from[0] - b.at[0], fy = from[1] - b.at[1];
                const float c = fx * fx + fy * fy - b.r * b.r;
                const float bb = fx * dx + fy * dy;
                if (c < 0) {
                    if (bb < 0 && 0 < best) {
                        best = 0;
                        const float l = std::max(0.001f, std::sqrt(fx * fx + fy * fy));
                        normal = {fx / l, fy / l, 0};
                        who = b.o;
                    }
                    continue;
                }
                const float aa = dx * dx + dy * dy;
                if (aa < 1e-6f || bb >= 0) continue;
                const float disc = bb * bb - aa * c;
                if (disc < 0) continue;
                const float t = (-bb - std::sqrt(disc)) / aa;
                if (t < 0 || t > 1 || t >= best) continue;
                best = t;
                const float hx = fx + dx * t, hy = fy + dy * t;
                const float l = std::max(0.001f, std::sqrt(hx * hx + hy * hy));
                normal = {hx / l, hy / l, 0};
                who = b.o;
            }
            return best;
        };
        const float mx = target[0] - loc[0], my = target[1] - loc[1];
        unreal::Vec3 n{};
        Object* who = nullptr;
        const float t = blockers.empty() ? 2.0f : sweep(loc, mx, my, n, who);
        if (t <= 1) {
            if (phys_logged(a))
                std::fprintf(stderr, "phys: player blocked by %s at %.2f of the move\n", rt.describe(Value::object(who)).c_str(), t);
            const float keep = std::max(0.0f, t - 0.01f);
            unreal::Vec3 stop{loc[0] + mx * keep, loc[1] + my * keep, target[2]};
            // The rest of the move, less the part into the blocker.
            float rx = mx * (1 - keep), ry = my * (1 - keep);
            const float into = rx * n[0] + ry * n[1];
            if (into < 0) {
                rx -= n[0] * into;
                ry -= n[1] * into;
            }
            const float vin = vel[0] * n[0] + vel[1] * n[1];
            if (vin < 0) {
                vel[0] -= n[0] * vin;
                vel[1] -= n[1] * vin;
            }
            target = stop;
            unreal::Vec3 n2{};
            Object* who2 = nullptr;
            float tw = 2;
            unreal::Vec3 nw{};
            const unreal::Vec3 slid{stop[0] + rx, stop[1] + ry, stop[2]};
            if ((rx != 0 || ry != 0) && sweep(stop, rx, ry, n2, who2) > 1 && !blocked(slid, tw, nw)) target = slid;
            if (who && bumped_.insert(a < who ? std::make_pair(a, who) : std::make_pair(who, a)).second) {
                notify_bump(a, who);
                notify_bump(who, a);
            }
        }
    }
    // Nor may the cylinder's side slip into a mover (a door's edge): keep
    // the part of the move along one axis that stays clear, else stay.
    if ((target[0] != loc[0] || target[1] != loc[1]) && !movers_.empty() && walk_into_mover(a, loc, target)) {
        const unreal::Vec3 along_x{target[0], loc[1], target[2]}, along_y{loc[0], target[1], target[2]};
        if (std::fabs(target[0] - loc[0]) >= std::fabs(target[1] - loc[1]) && !walk_into_mover(a, loc, along_x)) target = along_x;
        else if (!walk_into_mover(a, loc, along_y)) target = along_y;
        else if (!walk_into_mover(a, loc, along_x)) target = along_x;
        else target = {loc[0], loc[1], target[2]};
    }
    // Pushes from other actors must not end in a wall either.
    {
        float t3 = 2;
        unreal::Vec3 n3{};
        if ((target[0] != loc[0] || target[1] != loc[1]) && blocked(target, t3, n3)) {
            const float dx = target[0] - loc[0], dy = target[1] - loc[1];
            // Allow moves away from the wall, refuse moves into it.
            if (dx * n3[0] + dy * n3[1] < 0) target = {loc[0], loc[1], target[2]};
        }
    }
    // Ceilings: a cylinder rising (a jump) stops with its top under what it
    // meets, and loses its upward speed.
    if (target[2] > loc[2]) {
        const unreal::Vec3 from{target[0], target[1], loc[2] + height};
        if (auto roof = trace(from, {target[0], target[1], target[2] + height}); roof && roof->time > 0 && roof->normal[2] < 0) {
            target[2] = std::max(loc[2], roof->location[2] - height - kFloorGap);
            if (vel[2] > 0) vel[2] = 0;
        }
    }
    // Floors: look below the cylinder's bottom (a step's height further when walking).
    const float reach = physics == kPhysWalking ? kMaxStepHeight : 0.0f;
    unreal::Vec3 top{target[0], target[1], std::max(target[2], loc[2])};
    // A walker's floor is at most a step above its feet: Unreal sweeps the
    // whole cylinder down, and a surface already inside the cylinder higher
    // than a step (a pawn placed in a blocking volume, like the train's crate
    // stack) is one it starts in, not one it is lifted onto.
    if (physics == kPhysWalking) top[2] = std::min(top[2], target[2] - height + kMaxStepHeight);
    const unreal::Vec3 bottom{target[0], target[1], target[2] - height - reach};
    Object* floor_actor = nullptr;
    // A faller on its way up meets nothing below it: one that starts with
    // its bottom under the floor (a bean popped from inside a chest) rises
    // out of it, as Unreal's move sweeps only the way it goes.
    auto floor = physics == kPhysFalling && vel[2] > 0 ? std::nullopt : trace(top, bottom, &floor_actor);
    // UE2 collides an actor with the world by its box (CollisionRadius on X
    // and Y), not its centre line: a pawn stands on a ledge or a platform's
    // edge until its whole footprint is off it, and lands on one it only
    // partly meets (Ron letting go above a platform that is moving away).
    // The centre line answers most ticks; the footprint is asked only when it
    // finds no floor to stand on.
    if (!(physics == kPhysFalling && vel[2] > 0) && (!floor || floor->time <= 0 || floor->normal[2] < kMinFloorZ)) {
        Object* edge_actor = nullptr;
        if (auto edge = trace_extent(top, bottom, {radius, radius, 0}, &edge_actor);
            edge && edge->time > 0 && edge->normal[2] >= kMinFloorZ) {
            floor = edge;
            floor_actor = edge_actor;
        }
    }
    if (floor && floor->time > 0 && floor->normal[2] >= kMinFloorZ && physics == kPhysFalling && prop(a, "bBounce").as_bool()) {
        // Unreal's physFalling: a bouncing actor (bBounce) that meets the
        // floor gets HitWall, not Landed, and keeps falling; its HitWall
        // turns the velocity (a bean bouncing into place). It stays touching
        // the floor, so that a slow one meets it again at once and settles.
        target[2] = floor->location[2] + height + 0.1f;
        set_vec(prop(a, "Location"), target);
        set_vec(prop(a, "Velocity"), vel);
        Value normal = prop(a, "Location");
        set_vec(normal, floor->normal);
        notify_hit_wall(a, normal, floor_actor ? floor_actor : prop(a, "Level").o);
        return;
    }
    if (floor && floor->time > 0 && floor->normal[2] >= kMinFloorZ) {
        // Walking pawns stand a little above the floor, as the engine keeps
        // them (between its MINFLOORDIST 1.9 and MAXFLOORDIST 2.4).
        target[2] = floor->location[2] + height + kFloorGap;
        set_floor_base(a, floor_actor);
        set_vec(prop(a, "Floor"), floor->normal);  // Pawn.Floor: what it stands on (KW's sliding reads it)
        if (physics == kPhysFalling) {
            // UE2 physFalling moves the actor (MoveActor updates what it
            // touches) before processLanded calls Landed: HPHeroPawn.Landed
            // looks in Touching for an enabled SpongifyPad, a thin cylinder
            // on the floor that a falling pawn reaches only as it lands.
            vel[2] = 0;
            prop(a, "Physics") = Value::byte(kPhysWalking);
            set_vec(prop(a, "Location"), target);
            set_vec(prop(a, "Velocity"), vel);
            touch_now(a);
            Value normal = prop(a, "Location");
            set_vec(normal, floor->normal);
            notify_landed(a, normal);
            return;
        }
    } else if (floor && floor->time > 0 && physics == kPhysFalling) {
        // Too steep to stand on: a falling actor does not drop through it but
        // rests against it and slides down (its speed into the slope is lost).
        const unreal::Vec3& n = floor->normal;
        target = {floor->location[0] + n[0] * kFloorGap, floor->location[1] + n[1] * kFloorGap,
                  floor->location[2] + height + kFloorGap};
        const float vin = vel[0] * n[0] + vel[1] * n[1] + vel[2] * n[2];
        if (vin < 0)
            for (int k = 0; k < 3; ++k) vel[static_cast<std::size_t>(k)] -= n[static_cast<std::size_t>(k)] * vin;
    } else if (physics == kPhysWalking && ai_moving(a) &&
               !trace(target, {target[0], target[1], target[2] - height - kMaxStepHeight - kMaxAiDrop})) {
        // A pawn an AI move steers does not walk off a ledge with no floor
        // close below (the engine's AI keeps off ledges): it stops at the edge.
        target = {loc[0], loc[1], loc[2]};
        vel[0] = vel[1] = 0;
    } else if (physics == kPhysWalking) {
        if (std::getenv("LAPIFORS_PHYS_LOG")) {
            const auto below = trace(target, {target[0], target[1], target[2] - 2000});
            std::fprintf(stderr, "phys: %s falls at (%.1f %.1f %.1f) from (%.1f %.1f %.1f); height %.1f; ground %.1f n.z %.2f\n",
                         rt.describe(Value::object(a)).c_str(), target[0], target[1], target[2], loc[0], loc[1], loc[2],
                         height, below ? below->location[2] : -99999.0f, below ? below->normal[2] : 0.0f);
        }
        prop(a, "Physics") = Value::byte(kPhysFalling);
        set_floor_base(a, nullptr);
        rt.call(a, "Falling", {});
    }
    if (phys_logged(a) && !controlled_by_player(a))
        std::fprintf(stderr, "phys: %s physics %d (%.1f %.1f %.1f) -> (%.1f %.1f %.1f) vel (%.0f %.0f %.0f)\n", rt.describe(Value::object(a)).c_str(),
                     physics, loc[0], loc[1], loc[2], target[0], target[1], target[2], vel[0], vel[1], vel[2]);
    set_vec(prop(a, "Location"), target);
    set_vec(prop(a, "Velocity"), vel);
}

// Whether an actor blocks others with its collision cylinder. Brushes (movers,
// volumes) collide by their shape, and so do static meshes unless they ask for
// the cylinder: their shapes are in the triangle collision, not here (a moving
// one, such as a door, does not block yet).
bool World::collides_as_cylinder(Object* o) {
    static Class* brush = nullptr;
    if (!brush) brush = rt.find_class("Engine.Brush");
    if (brush && o->is_a(brush)) return false;
    constexpr int kDrawStaticMesh = 8;
    const CollisionProps c = collision_props(o);
    if (c.i(c.DrawType) == kDrawStaticMesh && !c.b(c.UseCylinder)) return false;
    return true;
}

// Whether a pawn is the player's (for traces that would be noise otherwise).
// The controller of a pawn (nullptr for other actors).
Object* World::pawn_controller(Object* actor) {
    if (!actor || !actor->cls) return nullptr;
    Property* p = find_prop(actor->cls, intern("Controller"));
    if (!p) return nullptr;
    Object* c = rt.property_ref(actor, *p, 0).o;
    return c && !prop(c, "bDeleteMe").as_bool() ? c : nullptr;
}

// Pawn.ModifyVelocity: "called by physics before applying new velocity for
// this tick; Velocity, Acceleration, etc. have been updated by the physics,
// but location hasn't" (Engine.u). The hippogriff keeps to its flight path
// this way. Only pawns whose script says something there are asked.
void World::modify_velocity(Object* a, float dt, const unreal::Vec3& old_vel, unreal::Vec3& loc, unreal::Vec3& vel) {
    static Class* pawn_class = rt.find_class("Engine", "Pawn");
    if (!pawn_class || !a->is_a(pawn_class)) return;
    static const NameId name = intern("ModifyVelocity");
    const Function* fn = rt.find_function(a, name);
    if (!fn || fn->owner == pawn_class) return;
    Value old = prop(a, "Velocity");
    set_vec(old, old_vel);
    set_vec(prop(a, "Velocity"), vel);
    rt.call(a, "ModifyVelocity", {Value::flt(dt), old});
    vel = vec_of(prop(a, "Velocity"));
    loc = vec_of(prop(a, "Location"));  // it may move the pawn (SetLocation)
}

void World::notify_bump(Object* actor, Object* other) {
    if (Object* c = pawn_controller(actor); c && rt.call(c, "NotifyBump", {Value::object(other)}).as_bool()) return;
    if (!prop(actor, "bDeleteMe").as_bool()) rt.call(actor, "Bump", {Value::object(other)});
}

void World::notify_landed(Object* actor, const Value& normal) {
    if (Object* c = pawn_controller(actor); c && rt.call(c, "NotifyLanded", {normal}).as_bool()) return;
    if (!prop(actor, "bDeleteMe").as_bool()) rt.call(actor, "Landed", {normal});
}

void World::notify_hit_wall(Object* actor, const Value& normal, Object* wall) {
    if (Object* c = pawn_controller(actor);
        c && rt.call(c, "NotifyHitWall", {normal, Value::object(wall)}).as_bool())
        return;
    if (!prop(actor, "bDeleteMe").as_bool()) rt.call(actor, "HitWall", {normal, Value::object(wall)});
}

// KW's native mount detection ("Called when physics detects a mount
// situation"): a walking or falling pawn (a jump reaches higher ledges:
// the script's bFallingMount) with a MaxMountHeight, pushed (by its
// Acceleration) into a wall whose top is a floor no higher than that above
// its feet, with room for its cylinder up there, gets Pawn.Mount(Delta, A):
// Delta from its Location to where it would stand on the ledge, A the wall's
// actor (a blocking volume or mesh, mountable by its bIsMountable, or the
// LevelInfo for the level's geometry, whose climbable parts are marked by
// MountVolumes). The script decides the rest
// (CanDoMount, MountVolume or bIsMountable, the climb animation).
bool World::try_mount(Object* pawn, const unreal::Vec3& wall_normal, Object* wall) {
    const float max_mount = prop(pawn, "MaxMountHeight").as_float();
    if (max_mount <= 0) return false;
    const unreal::Vec3 acc = vec_of(prop(pawn, "Acceleration"));
    float nx = wall_normal[0], ny = wall_normal[1];
    const float nl = std::sqrt(nx * nx + ny * ny);
    if (nl < 0.001f) return false;
    nx /= nl;
    ny /= nl;
    // Only when pushing into the wall, not sliding along it.
    const float acc_len = std::sqrt(acc[0] * acc[0] + acc[1] * acc[1]);
    if (acc_len < 0.01f || (acc[0] * nx + acc[1] * ny) / acc_len > -0.7f) return false;
    const float height = prop(pawn, "CollisionHeight").as_float();
    const float radius = prop(pawn, "CollisionRadius").as_float();
    const unreal::Vec3 loc = vec_of(prop(pawn, "Location"));
    const float feet = loc[2] - height;
    // Where the pawn would stand: a cylinder's width past its front.
    const float reach = radius * 2.0f + 4.0f;
    const float x = loc[0] - nx * reach, y = loc[1] - ny * reach;
    const bool log = std::getenv("LAPIFORS_PHYS_LOG") != nullptr;
    auto refuse = [&](const char* why) {
        if (log) std::fprintf(stderr, "phys: %s can't mount at (%.0f %.0f), feet %.0f: %s\n", rt.describe(Value::object(pawn)).c_str(), x, y, feet, why);
        return false;
    };
    auto floor = trace({x, y, feet + max_mount + 1.0f}, {x, y, feet + kMaxStepHeight});
    if (!floor || floor->normal[2] < kMinFloorZ) return refuse("no ledge within reach");
    const float top = floor->location[2];
    if (top - feet <= kMaxStepHeight) return false;  // a step: walked onto
    // Room for the cylinder: straight up from here, then across onto the ledge.
    const float stand = top + height + kFloorGap;
    if (trace(loc, {loc[0], loc[1], stand + height})) return refuse("no room above");
    if (trace({loc[0], loc[1], stand + height * 0.5f}, {x, y, stand + height * 0.5f})) return refuse("no room across");
    if (trace({loc[0], loc[1], stand}, {x, y, stand})) return refuse("no room across at the feet");
    // A is what was hit: a blocking volume or mesh actor (KWPawn.Mount takes
    // it when bIsMountable, as the train's second crate stack is), or the
    // LevelInfo for BSP, which needs a touched MountVolume.
    Object* a = wall ? wall : level;
    Value delta = prop(pawn, "Location");
    set_vec(delta, {x - loc[0], y - loc[1], stand - loc[2]});
    if (log)
        std::fprintf(stderr, "phys: %s may mount %s: ledge %.0f above its feet\n", rt.describe(Value::object(pawn)).c_str(),
                     rt.describe(Value::object(a)).c_str(), top - feet);
    return rt.call(pawn, "Mount", {delta, Value::object(a)}).as_bool();
}

bool World::controlled_by_player(Object* pawn) {
    Object* c = prop(pawn, "Controller").o;
    static Class* player_controller = nullptr;
    if (!player_controller) player_controller = rt.find_class("Engine.PlayerController");
    return c && player_controller && c->is_a(player_controller);
}

// Touch and UnTouch: moving actors against everything that collides with
// actors, as overlapping collision cylinders (Unreal's Touching list).
// A change to an actor's collision (SetCollision, SetCollisionSize) touches
// and untouches at once, as in Unreal: the actor counts as moved and the
// touch pass runs now. A change made by a Touch handler during a pass waits
// for the next tick.
// Unreal's FindSpot, for SetLocation (FarMoveActor): an actor that collides
// with the world may not be placed with its cylinder cut into level
// geometry. A spot that does is nudged out by as much as it overlaps; if
// it still overlaps after that, the move fails. Probes go out from the
// cylinder's centre (8 directions at 3 heights, and up and down), so only
// surfaces actually inside the cylinder count.
bool World::find_spot(Object* a, unreal::Vec3& spot) {
    const float r = prop(a, "CollisionRadius").as_float() - 1.0f;
    const float h = prop(a, "CollisionHeight").as_float() - 1.0f;
    if (r <= 0 || h <= 0) return true;
    const float drop = cylinder_drop(rt, a);
    struct PolygonMode {
        bool& flag;
        bool old;
        ~PolygonMode() { flag = old; }
    } polygon_mode{polygon_traces_, polygon_traces_};
    polygon_traces_ = true;
    // How far the cylinder at `c` must move to be clear (zero when clear).
    const auto overlap = [&](const unreal::Vec3& c, unreal::Vec3& push) {
        push = {0, 0, 0};
        bool any = false;
        const auto probe = [&](const unreal::Vec3& from, const unreal::Vec3& d, float len) {
            Object* who = nullptr;
            const auto hit = trace(from, {from[0] + d[0] * len, from[1] + d[1] * len, from[2] + d[2] * len}, &who);
            if (!hit || (who && is_mover(who))) return;
            const float depth = (1.0f - hit->time) * len;
            if (depth < 0.5f) return;  // touching, not cut into
            if (std::getenv("LAPIFORS_SPOT_LOG")) std::fprintf(stderr, "spot: probe (%.0f %.0f %.0f) dir (%.1f %.1f %.1f) len %.0f hits at %.2f%s%s\n", from[0], from[1], from[2], d[0], d[1], d[2], len, hit->time, who ? " actor " : "", who ? rt.describe(Value::object(who)).c_str() : "");
            for (int i = 0; i < 3; ++i)
                if (std::fabs(d[i]) > 0.01f && std::fabs(-d[i] * depth) > std::fabs(push[i])) push[i] = -d[i] * depth;
            any = true;
        };
        const unreal::Vec3 centre{c[0], c[1], c[2] - drop};
        probe(centre, {0, 0, -1}, h);
        probe(centre, {0, 0, 1}, h);
        for (float dz : {-0.7f * h, 0.0f, 0.7f * h})
            for (int i = 0; i < 8; ++i) {
                const float ang = static_cast<float>(i) * 0.785398f;
                probe({centre[0], centre[1], centre[2] + dz}, {std::cos(ang), std::sin(ang), 0}, r);
            }
        return any;
    };
    // Nudge out (a corner can take a second push), each push pulled back a
    // little further so the cylinder ends just clear of the surface.
    unreal::Vec3 at = spot, push{};
    for (int i = 0; i < 3; ++i) {
        // A centre inside solid space (behind a wall, or outside the level)
        // has no spot: FindSpot's point check fails there.
        if (model && unreal::bsp_point_solid(*model, {at[0], at[1], at[2] - drop})) return false;
        if (!overlap(at, push)) {
            spot = at;
            return true;
        }
        for (int k = 0; k < 3; ++k) at[k] += push[k] + (push[k] > 0 ? 0.5f : push[k] < 0 ? -0.5f : 0.0f);
    }
    return false;
}

// Unreal's MoveActor for the Move and MoveSmooth natives: an actor that
// collides with the world stops where its cylinder meets level geometry
// (probes along the move at the cylinder's middle, top and bottom, as
// walking does). With `slide`, the rest of the move runs along the wall
// (MoveSmooth). Returns whether the whole move was made.
bool World::move_actor(Object* a, const unreal::Vec3& delta, bool slide) {
    Value& loc_value = prop(a, "Location");
    unreal::Vec3 loc = vec_of(loc_value);
    const float len = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
    const float r = prop(a, "CollisionRadius").as_float();
    const float h = prop(a, "CollisionHeight").as_float();
    bool whole = true;
    unreal::Vec3 d = delta;
    // LAPIFORS_NO_MOVE_COLLIDE=1 turns the sweep off (for comparing runs).
    static const bool collide = std::getenv("LAPIFORS_NO_MOVE_COLLIDE") == nullptr;
    if (collide && len > 0.001f && prop(a, "bCollideWorld").as_bool() && r > 0 && h > 0) {
        struct PolygonMode {
            bool& flag;
            bool old;
            ~PolygonMode() { flag = old; }
        } polygon_mode{polygon_traces_, polygon_traces_};
        polygon_traces_ = true;
        // Volumes block only actors that collide with actors (as walking).
        struct VolumeMode {
            bool& flag;
            bool old;
            ~VolumeMode() { flag = old; }
        } volume_mode{skip_volumes_, skip_volumes_};
        skip_volumes_ = !prop(a, "bCollideActors").as_bool();
        // Unreal's IsBlockedBy: world geometry (static meshes, blocking volumes)
        // blocks a player's pawn by its bBlockPlayers and anything else by its
        // bBlockActors (a KWBlockingVolume can keep only NPCs to their paths).
        struct KindMode {
            int& kind;
            int old;
            ~KindMode() { kind = old; }
        } kind_mode{mover_kind_, mover_kind_};
        mover_kind_ = controlled_by_player(a) ? 1 : 2;
        const float drop = cylinder_drop(rt, a);
        // The earliest hit of a move by `m` from `from` (2 when clear).
        const auto first_hit = [&](const unreal::Vec3& from, const unreal::Vec3& m, unreal::Vec3& normal) {
            const float l = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            if (l < 0.001f) return 2.0f;
            const float hl = std::sqrt(m[0] * m[0] + m[1] * m[1]);
            // Lead by the cylinder's edge in the direction of travel.
            const unreal::Vec3 lead{hl > 0.001f ? m[0] / hl * r : 0, hl > 0.001f ? m[1] / hl * r : 0,
                                    m[2] > 0 ? h : m[2] < 0 ? -h : 0};
            float best = 2;
            for (float dz : {-0.7f * h, 0.0f, 0.7f * h}) {
                const unreal::Vec3 s{from[0], from[1], from[2] - drop + (lead[2] != 0 ? 0 : dz)};
                const unreal::Vec3 e{s[0] + m[0] + lead[0], s[1] + m[1] + lead[1], s[2] + m[2] + lead[2]};
                Object* who = nullptr;
                if (auto hit = trace(s, e, &who); hit && !(who && is_mover(who))) {
                    // Time along the actor's own move, not along the led segment.
                    const float full = std::sqrt((e[0] - s[0]) * (e[0] - s[0]) + (e[1] - s[1]) * (e[1] - s[1]) + (e[2] - s[2]) * (e[2] - s[2]));
                    const float lead_len = full - l;
                    const float t = (hit->time * full - lead_len) / l;
                    if (std::getenv("LAPIFORS_SPOT_LOG")) std::fprintf(stderr, "spot: move probe (%.0f %.0f %.0f)->(%.0f %.0f %.0f) hits at %.2f normal (%.2f %.2f %.2f)%s owner %u\n", s[0], s[1], s[2], e[0], e[1], e[2], hit->time, hit->normal[0], hit->normal[1], hit->normal[2], who ? rt.describe(Value::object(who)).c_str() : "", hit->owner);
                    if (t < best) {
                        best = std::max(0.0f, t);
                        normal = hit->normal;
                    }
                }
                if (lead[2] != 0) break;  // a vertical move needs one probe
            }
            return best;
        };
        unreal::Vec3 n{};
        const float t = first_hit(loc, d, n);
        if (t <= 1) {
            whole = false;
            const float keep = std::max(0.0f, t - 0.1f / len);
            const unreal::Vec3 rest{d[0] * (1 - keep), d[1] * (1 - keep), d[2] * (1 - keep)};
            d = {d[0] * keep, d[1] * keep, d[2] * keep};
            if (slide) {
                const float into = rest[0] * n[0] + rest[1] * n[1] + rest[2] * n[2];
                unreal::Vec3 along{rest[0] - n[0] * into, rest[1] - n[1] * into, rest[2] - n[2] * into};
                const unreal::Vec3 mid{loc[0] + d[0], loc[1] + d[1], loc[2] + d[2]};
                unreal::Vec3 n2{};
                const float t2 = first_hit(mid, along, n2);
                if (t2 <= 1) {
                    const float l2 = std::sqrt(along[0] * along[0] + along[1] * along[1] + along[2] * along[2]);
                    const float k = std::max(0.0f, t2 - 0.1f / std::max(l2, 0.001f));
                    along = {along[0] * k, along[1] * k, along[2] * k};
                }
                for (int i = 0; i < 3; ++i) d[i] += along[i];
            }
        }
    }
    static const bool log = std::getenv("LAPIFORS_MOVE_LOG") != nullptr;
    if (log && !whole) std::fprintf(stderr, "move: %s of %s at (%.0f %.0f %.0f) r %.1f h %.1f actors %d stopped after (%.0f %.0f %.0f) of (%.0f %.0f %.0f)\n", slide ? "MoveSmooth" : "Move",
                                     rt.describe(Value::object(a)).c_str(), loc[0], loc[1], loc[2], r, h, prop(a, "bCollideActors").as_bool(), d[0], d[1], d[2], delta[0], delta[1], delta[2]);
    for (std::size_t i = 0; i < 3 && i < loc_value.elems.size(); ++i) loc_value.elems[i].f = loc[i] + d[i];
    update_zone(a);
    touch_now(a);
    return whole;
}

void World::touch_now(Object* a) {
    if (in_touching_ || !begun_play) return;
    last_location_.erase(a);
    // As UE2's MoveActor and SetCollision: what this actor touches is
    // brought up to date now, against everything else as it stands; other
    // actors' moves are dealt with by their own moves or the tick's update.
    // Static actors, movers and volumes take the whole update (rare).
    if (!volume_class_) volume_class_ = rt.find_class("Engine", "Volume");
    if (!a || prop(a, "bStatic").as_bool() || is_mover(a) || (volume_class_ && a->is_a(volume_class_))) {
        update_touching();
        return;
    }
    Guard guard(in_touching_);
    std::set<std::pair<Object*, Object*>> now;
    const auto pair_of = [](Object* x, Object* y) { return x < y ? std::make_pair(x, y) : std::make_pair(y, x); };
    if (!prop(a, "bDeleteMe").as_bool() && prop(a, "bCollideActors").as_bool()) {
        const TouchShape m = touch_shape(a);
        const float a_reach = touch_reach(collision_props(a));
        bool a_blocks = false, a_player = false, asked = false;
        const std::vector<Object*>& all = colliders();
        for (std::uint32_t i : colliders_near(m.l[0] - a_reach, m.l[1] - a_reach, m.l[0] + a_reach, m.l[1] + a_reach)) {
            Object* o = all[i];
            if (o == a || prop(o, "bDeleteMe").as_bool() || !prop(o, "bCollideActors").as_bool() || is_mover(o)) continue;
            if (volume_class_ && o->is_a(volume_class_)) {
                if (!volume_shape(o)) continue;
                const VolumePlace& pl = volume_place(o);
                const float r = m.r, h = m.h;
                if (m.l[0] + r < pl.lo[0] || m.l[0] - r > pl.hi[0] || m.l[1] + r < pl.lo[1] || m.l[1] - r > pl.hi[1] ||
                    m.l[2] + h < pl.lo[2] || m.l[2] - h > pl.hi[2])
                    continue;
                if (!asked) {
                    asked = true;
                    a_blocks = prop(a, "bBlockActors").as_bool();
                    a_player = controlled_by_player(a);
                }
                if (a_player ? prop(o, "bBlockPlayers").as_bool() : a_blocks && prop(o, "bBlockActors").as_bool()) continue;
                if (volume_overlaps(o, a)) now.insert(pair_of(o, a));
                continue;
            }
            const CollisionProps oc = collision_props(o);
            const Value* where = oc.v(oc.Location);
            if (where && where->elems.size() >= 3) {
                const float dx = where->elems[0].as_float() - m.l[0], dy = where->elems[1].as_float() - m.l[1],
                            dz = where->elems[2].as_float() - m.l[2];
                const float reach = a_reach + touch_reach(oc);
                if (dx * dx + dy * dy + dz * dz > reach * reach) continue;
            }
            if (touch_shapes_overlap(m, touch_shape(o))) now.insert(pair_of(a, o));
        }
    }
    // Only this actor's pairs change.
    std::set<std::pair<Object*, Object*>> next;
    for (const auto& pair : touching_)
        if (pair.first != a && pair.second != a) next.insert(pair);
    for (const auto& pair : now) next.insert(pair);
    apply_touching(std::move(next));
}

World::TouchShape World::touch_shape(Object* o) {
    // KW's collision shapes (Actor.CollideType): CT_Cylinder, an upright
    // cylinder (see cylinder_drop), or CT_Box, a box turned with the
    // actor, CollisionRadius/Width/Height its half sizes on X/Y/Z.
    constexpr float kRotToRad = 2.0f * 3.14159265f / 65536.0f;
    TouchShape c;
    c.l = vec_of(prop(o, "Location"));
    c.r = prop(o, "CollisionRadius").as_float();
    c.h = prop(o, "CollisionHeight").as_float();
    const float width = prop(o, "CollisionWidth").as_float();
    if (prop(o, "CollideType").as_int() == 1) {
        c.box = true;
        c.bx = c.r;
        c.by = width;
        c.r = std::sqrt(c.bx * c.bx + c.by * c.by);
        const Value& rv = prop(o, "Rotation");
        std::array<float, 3> rot{};
        for (std::size_t k = 0; k < 3 && k < rv.elems.size(); ++k) rot[k] = static_cast<float>(rv.elems[k].as_int()) * kRotToRad;
        const render::Mat4 t = render::unreal_transform({0, 0, 0}, rot, {1, 1, 1});
        for (std::size_t k = 0; k < 3; ++k) {
            c.ax[k] = t.m[0 + k];
            c.ay[k] = t.m[4 + k];
            c.az[k] = t.m[8 + k];
        }
    }
    return c;
}

float World::touch_reach(const CollisionProps& c) {
    float r = std::fabs(c.f(c.Radius));
    if (c.i(c.CollideType) == 1) r = std::sqrt(r * r + c.f(c.Width) * c.f(c.Width));  // a box: its corner
    // Twice the radius and the height bound every test of overlap: the
    // cylinders' (radii and heights added) and a box's (its half sizes on
    // three axes, each grown by the other's radius or height).
    return 2 * r + std::fabs(c.f(c.Height));
}

bool World::touch_shapes_overlap(const TouchShape& m, const TouchShape& o) {
    // Whether a box and another shape (taken as an upright cylinder, or a
    // box's bounding cylinder) overlap: the other's centre, in the box's
    // frame, within the box grown by its radius and half height.
    const auto box_overlaps = [](const TouchShape& b, const TouchShape& x) {
        const unreal::Vec3 d{x.l[0] - b.l[0], x.l[1] - b.l[1], x.l[2] - b.l[2]};
        const auto dot = [](const unreal::Vec3& u, const unreal::Vec3& v) { return u[0] * v[0] + u[1] * v[1] + u[2] * v[2]; };
        return std::fabs(dot(d, b.ax)) <= b.bx + x.r && std::fabs(dot(d, b.ay)) <= b.by + x.r && std::fabs(dot(d, b.az)) <= b.h + x.h;
    };
    if (m.box || o.box) return m.box ? box_overlaps(m, o) : box_overlaps(o, m);
    const float r = m.r + o.r, h = m.h + o.h;
    const float dx = m.l[0] - o.l[0], dy = m.l[1] - o.l[1];
    return dx * dx + dy * dy <= r * r && std::fabs(m.l[2] - o.l[2]) <= h;
}

namespace {
constexpr float kColliderCell = 512.0f;
constexpr int kColliderMaxSpan = 16;  // cells across; anything wider is unplaced
std::uint64_t collider_cell_key(int x, int y) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(y);
}
int collider_cell(float v) { return static_cast<int>(std::floor(v / kColliderCell)); }
}  // namespace

const std::vector<Object*>& World::colliders() {
    if (!colliders_valid_) {
        colliders_.clear();
        collider_cells_.clear();
        colliders_unplaced_.clear();
        if (!volume_class_) volume_class_ = rt.find_class("Engine", "Volume");
        for (Object* a : actors) {
            const CollisionProps c = collision_props(a);
            if (c.b(c.DeleteMe) || !c.b(c.CollideActors)) continue;
            const auto index = static_cast<std::uint32_t>(colliders_.size());
            colliders_.push_back(a);
            const Value* where = c.v(c.Location);
            const bool placeable = where && where->elems.size() >= 3 && prop(a, "bStatic").as_bool() && !is_mover(a) &&
                                   !(volume_class_ && a->is_a(volume_class_));
            const float reach = touch_reach(c);
            if (!placeable || !(reach < kColliderCell * kColliderMaxSpan)) {
                colliders_unplaced_.push_back(index);
                continue;
            }
            const float x = where->elems[0].as_float(), y = where->elems[1].as_float();
            for (int cx = collider_cell(x - reach); cx <= collider_cell(x + reach); ++cx)
                for (int cy = collider_cell(y - reach); cy <= collider_cell(y + reach); ++cy)
                    collider_cells_[collider_cell_key(cx, cy)].push_back(index);
        }
        colliders_valid_ = true;
    }
    return colliders_;
}

std::vector<std::uint32_t> World::colliders_near(float x0, float y0, float x1, float y1) {
    colliders();
    std::vector<std::uint32_t> out;
    const int cx0 = collider_cell(std::min(x0, x1)), cx1 = collider_cell(std::max(x0, x1));
    const int cy0 = collider_cell(std::min(y0, y1)), cy1 = collider_cell(std::max(y0, y1));
    const bool all = !(std::isfinite(x0) && std::isfinite(x1) && std::isfinite(y0) && std::isfinite(y1)) ||
                     static_cast<long long>(cx1 - cx0 + 1) * (cy1 - cy0 + 1) > 64;
    if (all) {
        out.resize(colliders_.size());
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<std::uint32_t>(i);
        return out;
    }
    out = colliders_unplaced_;
    for (int cx = cx0; cx <= cx1; ++cx)
        for (int cy = cy0; cy <= cy1; ++cy)
            if (auto it = collider_cells_.find(collider_cell_key(cx, cy)); it != collider_cells_.end())
                out.insert(out.end(), it->second.begin(), it->second.end());
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    static const bool check = std::getenv("LAPIFORS_GRID_CHECK") != nullptr;
    if (check) {
        // Every collider left out must be static and as far off as it was placed.
        std::vector<char> in(colliders_.size(), 0);
        for (std::uint32_t i : out) in[i] = 1;
        for (std::size_t i = 0; i < colliders_.size(); ++i) {
            if (in[i]) continue;
            Object* a = colliders_[i];
            const CollisionProps c = collision_props(a);
            const Value* where = c.v(c.Location);
            const float reach = touch_reach(c);
            const float x = where->elems[0].as_float(), y = where->elems[1].as_float();
            if (x + reach >= std::min(x0, x1) && x - reach <= std::max(x0, x1) && y + reach >= std::min(y0, y1) &&
                y - reach <= std::max(y0, y1))
                std::fprintf(stderr, "grid check: %s at (%.0f %.0f) reach %.0f left out of (%.0f %.0f)-(%.0f %.0f)\n",
                             rt.describe(Value::object(a)).c_str(), x, y, reach, x0, y0, x1, y1);
        }
    }
    return out;
}

void World::update_touching() {
    if (in_touching_) return;
    Guard guard(in_touching_);
    std::set<std::pair<Object*, Object*>> now;
    std::vector<Object*> colliders;
    // Movers touch by their shape, not a cylinder: left out for now.
    // Volumes touch by their brush's shape (below), not a cylinder.
    if (!volume_class_) volume_class_ = rt.find_class("Engine", "Volume");
    std::vector<Object*> volumes;
    for (Object* a : World::colliders()) {
        if (prop(a, "bDeleteMe").as_bool() || !prop(a, "bCollideActors").as_bool() || is_mover(a)) continue;
        if (volume_class_ && a->is_a(volume_class_)) {
            if (volume_shape(a)) volumes.push_back(a);
            continue;
        }
        colliders.push_back(a);
    }
    // Actors that moved this tick, by physics or by SetLocation (the spell
    // cursor), are tested against everything; pairs where neither moved keep
    // touching as they were.
    std::set<Object*> moved;
    std::map<Object*, unreal::Vec3> seen;
    for (Object* m : colliders) {
        if (prop(m, "bStatic").as_bool()) continue;
        const unreal::Vec3 l = vec_of(prop(m, "Location"));
        seen[m] = l;
        auto it = last_location_.find(m);
        // An actor that has just been spawned or switched its collision on
        // (the spell cursor while the fire button is held) touches what it
        // overlaps. On the level's first tick nothing has: overlaps saved in
        // the map do not touch anew.
        const bool fresh = it == last_location_.end();
        if (prop(m, "Physics").as_int() != 0 || (fresh && touching_primed_) || (!fresh && it->second != l)) moved.insert(m);
    }
    last_location_ = std::move(seen);
    touching_primed_ = true;
    for (const auto& pair : touching_)
        if (!moved.count(pair.first) && !moved.count(pair.second) && !prop(pair.first, "bDeleteMe").as_bool() &&
            !prop(pair.second, "bDeleteMe").as_bool() && prop(pair.first, "bCollideActors").as_bool() &&
            prop(pair.second, "bCollideActors").as_bool())
            now.insert(pair);
    // Each moved actor is tested against the colliders near it: the
    // colliders sit in a grid of cells on X and Y (large ones, like volumes
    // spanning a room, are tested by everything).
    std::vector<TouchShape> cyl(colliders.size());
    for (std::size_t i = 0; i < colliders.size(); ++i) cyl[i] = touch_shape(colliders[i]);
    constexpr float kCell = 512.0f;
    constexpr int kMaxSpan = 4;  // cells across; wider colliders go in `large`
    const auto cell_of = [](float v) { return static_cast<std::int64_t>(std::floor(v / kCell)); };
    const auto key_of = [](std::int64_t x, std::int64_t y) { return (x << 32) ^ (y & 0xffffffff); };
    std::unordered_map<std::int64_t, std::vector<std::uint32_t>> grid;
    std::vector<std::uint32_t> large;
    for (std::size_t i = 0; i < colliders.size(); ++i) {
        const TouchShape& c = cyl[i];
        const std::int64_t x0 = cell_of(c.l[0] - c.r), x1 = cell_of(c.l[0] + c.r);
        const std::int64_t y0 = cell_of(c.l[1] - c.r), y1 = cell_of(c.l[1] + c.r);
        if (x1 - x0 >= kMaxSpan || y1 - y0 >= kMaxSpan) {
            large.push_back(static_cast<std::uint32_t>(i));
            continue;
        }
        for (std::int64_t x = x0; x <= x1; ++x)
            for (std::int64_t y = y0; y <= y1; ++y) grid[key_of(x, y)].push_back(static_cast<std::uint32_t>(i));
    }
    const auto test = [&](std::size_t mi, std::size_t oi) {
        if (mi == oi) return;
        if (!touch_shapes_overlap(cyl[mi], cyl[oi])) return;
        // One record per pair, whichever moved.
        Object* a = colliders[mi];
        Object* b = colliders[oi];
        now.insert(a < b ? std::make_pair(a, b) : std::make_pair(b, a));
    };
    for (std::size_t mi = 0; mi < colliders.size(); ++mi) {
        if (!moved.count(colliders[mi])) continue;
        const TouchShape& m = cyl[mi];
        const bool m_large = cell_of(m.l[0] + m.r) - cell_of(m.l[0] - m.r) >= kMaxSpan ||
                             cell_of(m.l[1] + m.r) - cell_of(m.l[1] - m.r) >= kMaxSpan;
        if (m_large) {  // a large mover: everything
            for (std::size_t oi = 0; oi < colliders.size(); ++oi) test(mi, oi);
            continue;
        }
        for (std::uint32_t oi : large) test(mi, oi);
        // Colliders spanning several cells are met more than once: `now` is a set.
        for (std::int64_t x = cell_of(m.l[0] - m.r); x <= cell_of(m.l[0] + m.r); ++x)
            for (std::int64_t y = cell_of(m.l[1] - m.r); y <= cell_of(m.l[1] + m.r); ++y)
                if (auto it = grid.find(key_of(x, y)); it != grid.end())
                    for (std::uint32_t oi : it->second) test(mi, oi);
    }
    // Moved actors against the volumes (by their brush's world bounds first).
    struct VolumeBox {
        Object* v;
        unreal::Vec3 lo, hi;
        bool blocks_actors, blocks_players;
    };
    std::vector<VolumeBox> boxes;
    for (Object* v : volumes) {
        const VolumePlace& pl = volume_place(v);
        boxes.push_back({v, pl.lo, pl.hi, prop(v, "bBlockActors").as_bool(), prop(v, "bBlockPlayers").as_bool()});
    }
    if (!boxes.empty())
        for (std::size_t mi = 0; mi < colliders.size(); ++mi) {
            Object* o = colliders[mi];
            if (!moved.count(o)) continue;
            const TouchShape& c = cyl[mi];
            const float r = c.r, h = c.h;
            bool o_blocks = false, o_player = false, asked = false;
            for (const VolumeBox& b : boxes) {
                if (c.l[0] + r < b.lo[0] || c.l[0] - r > b.hi[0] || c.l[1] + r < b.lo[1] || c.l[1] - r > b.hi[1] ||
                    c.l[2] + h < b.lo[2] || c.l[2] - h > b.hi[2])
                    continue;
                if (!asked) {
                    asked = true;
                    o_blocks = prop(o, "bBlockActors").as_bool();
                    o_player = controlled_by_player(o);
                }
                // An actor the volume blocks bumps it rather than touching it.
                if (o_player ? b.blocks_players : o_blocks && b.blocks_actors) continue;
                if (volume_overlaps(b.v, o)) now.insert(b.v < o ? std::make_pair(b.v, o) : std::make_pair(o, b.v));
            }
        }
    apply_touching(std::move(now));
}

// Sends Touch for pairs in `now` not touching before and UnTouch for pairs
// no longer in it, keeping each actor's Touching array, then keeps `now`.
void World::apply_touching(std::set<std::pair<Object*, Object*>> now) {
    static const bool log = std::getenv("LAPIFORS_TOUCH_LOG") != nullptr;
    // UE2 keeps each actor's Touching array: BeginTouch adds both actors to
    // each other's before the Touch events, EndTouch takes each out after its
    // UnTouch (AActor::BeginTouch/EndTouch). Scripts read it (HPHeroPawn.Landed
    // looks there for the Spongify pad it landed on).
    const auto touching_list = [&](Object* a, Object* other, bool add) {
        Value& list = prop(a, "Touching");
        if (list.type != ValueType::Array) return;
        auto& e = list.elems;
        const auto it = std::find_if(e.begin(), e.end(), [&](const Value& v) { return v.o == other; });
        if (add && it == e.end()) e.push_back(Value::object(other));
        if (!add && it != e.end()) e.erase(it);
    };
    for (const auto& pair : now)
        if (!touching_.count(pair)) {
            if (log)
                std::fprintf(stderr, "touch: %s and %s\n", rt.describe(Value::object(pair.first)).c_str(),
                             rt.describe(Value::object(pair.second)).c_str());
            touching_list(pair.first, pair.second, true);
            touching_list(pair.second, pair.first, true);
            rt.call(pair.first, "Touch", {Value::object(pair.second)});
            rt.call(pair.second, "Touch", {Value::object(pair.first)});
        }
    for (const auto& pair : touching_)
        if (!now.count(pair)) {
            if (!prop(pair.first, "bDeleteMe").as_bool()) rt.call(pair.first, "UnTouch", {Value::object(pair.second)});
            touching_list(pair.first, pair.second, false);
            if (!prop(pair.second, "bDeleteMe").as_bool()) rt.call(pair.second, "UnTouch", {Value::object(pair.first)});
            touching_list(pair.second, pair.first, false);
        }
    touching_ = std::move(now);
}

// Unreal's performPhysics ends by testing the actor's zone KillZ: below it the
// actor FellOutOfWorld (a pawn dies, anything else is destroyed). bSoftKillZ
// gives a falling actor 2000 units of grace; one that has landed gets none.
void World::check_kill_z(Object* a, float old_z) {
    if (prop(a, "bDeleteMe").as_bool() || prop(a, "bIgnoreOutOfWorld").as_bool()) return;
    const Value& region = prop(a, "Region");
    Object* zone = region.type == ValueType::Struct && !region.elems.empty() ? region.elems[0].o : nullptr;
    if (!zone) zone = level;
    if (!zone) return;
    const float kill_z = prop(zone, "KillZ").as_float();
    const float z = vec_of(prop(a, "Location"))[2];
    const bool soft = prop(zone, "bSoftKillZ").as_bool() && prop(a, "Physics").as_int() == kPhysFalling && old_z >= kill_z - 2000.0f;
    if (z >= (soft ? kill_z - 2000.0f : kill_z)) return;
    if (std::getenv("LAPIFORS_PHYS_LOG"))
        std::fprintf(stderr, "phys: %s fell out of the world at z %.0f (KillZ %.0f)\n", rt.describe(Value::object(a)).c_str(), z, kill_z);
    rt.call(a, "FellOutOfWorld", {Value::byte(static_cast<std::uint8_t>(prop(zone, "KillZType").as_int()))});
}

void World::carry_based(Object* base, const unreal::Vec3& delta, int depth) {
    if (depth > 8) return;  // a loop of bases
    for (Object* o : std::vector<Object*>(actors)) {
        if (o == base || prop(o, "Base").o != base || prop(o, "bDeleteMe").as_bool() || prop(o, "bStatic").as_bool()) continue;
        if (prop(o, "AttachmentBone").i) continue;  // follows its bone (bones.cpp)
        Value& loc = prop(o, "Location");
        if (loc.elems.size() < 3) continue;
        for (std::size_t k = 0; k < 3; ++k) loc.elems[k] = Value::flt(loc.elems[k].as_float() + delta[k]);
        carry_based(o, delta, depth + 1);
    }
}

void World::tick_physics(float dt) {
    if (!model || dt <= 0) return;
    // Which static meshes and blocking volumes scripts have switched off (read
    // once a tick: traces test many triangles).
    collision_owner_gone_.assign(collision_owners_.size(), 0);
    if (collision_owner_volume_.size() != collision_owners_.size()) {
        static Class* volume = rt.find_class("Engine", "Volume");
        collision_owner_volume_.assign(collision_owners_.size(), 0);
        for (std::size_t i = 0; i < collision_owners_.size(); ++i)
            collision_owner_volume_[i] = volume && collision_owners_[i] && collision_owners_[i]->is_a(volume);
    }
    for (std::size_t i = 0; i < collision_owners_.size(); ++i) {
        Object* o = collision_owners_[i];
        const bool players = prop(o, "bBlockPlayers").as_bool(), others = prop(o, "bBlockActors").as_bool();
        collision_owner_gone_[i] = static_cast<char>(
            (prop(o, "bDeleteMe").as_bool() || !prop(o, "bCollideActors").as_bool() || !(players || others) ? 1 : 0) |
            (players ? 0 : 2) | (others ? 0 : 4));
    }
    tick_movers(dt);
    mover_contacts_now_.clear();
    for (Object* a : std::vector<Object*>(actors)) {
        const CollisionProps c = collision_props(a);
        if (c.b(c.DeleteMe)) continue;
        const int physics = c.i(c.Physics);
        // Most actors have no physics: where they were matters only to one
        // that has (falling below KillZ, carrying what stands on it).
        const unreal::Vec3 before = physics != 0 ? vec_of(prop(a, "Location")) : unreal::Vec3{0, 0, 0};
        const float old_z = before[2];
        if (physics == kPhysProjectile) move_projectile(a, dt);
        else if (physics == kPhysTrailer) trail_owner(a);
        else if ((physics == kPhysWalking || physics == kPhysFalling) && prop(a, "bCollideWorld").as_bool()) {
            // A faller whose centre is inside solid space (placed there) is
            // stuck, as Unreal's move checks hit at once from inside solid.
            const unreal::Vec3 at = vec_of(prop(a, "Location"));
            if (!(physics == kPhysFalling && unreal::bsp_point_solid(*model, {at[0], at[1], at[2] - cylinder_drop(rt, a)})))
                walk_or_fall(a, dt);
        }
        else if (physics == kPhysFlying || physics == kPhysSwimming) fly_or_swim(a, dt);
        static Class* interpolation_manager = rt.find_class("kwGame", "InterpolationManager");
        if (interpolation_manager && a->is_a(interpolation_manager)) follow_spline(a, dt);
        // Turning: a pawn with a controller is turned by it (World::turn_pawn);
        // movers and interpolating actors follow their keys.
        if (physics != 0 && physics != kPhysMovingBrush && physics != kPhysInterpolating && !(prop(a, "Controller").o && a->is_a(pawn_class())))
            physics_rotation(a, dt);
        if (physics != 0 && physics != kPhysMovingBrush && !prop(a, "bDeleteMe").as_bool()) {
            const unreal::Vec3 after = vec_of(prop(a, "Location"));
            const unreal::Vec3 delta{after[0] - before[0], after[1] - before[1], after[2] - before[2]};
            if (delta[0] != 0 || delta[1] != 0 || delta[2] != 0) carry_based(a, delta);
        }
        if (physics != 0) check_kill_z(a, old_z);
    }
    // Bump once when an actor walks into a mover (not every tick it pushes).
    for (const auto& [pawn, mover] : mover_contacts_now_) {
        if (mover_contacts_.count({pawn, mover}) || prop(pawn, "bDeleteMe").as_bool() || prop(mover, "bDeleteMe").as_bool()) continue;
        if (std::getenv("LAPIFORS_MOVER_LOG"))
        {
            const unreal::Vec3 at = vec_of(prop(pawn, "Location"));
            std::fprintf(stderr, "mover: %s at (%.0f,%.0f,%.0f) bumps %s\n", rt.describe(Value::object(pawn)).c_str(), at[0], at[1],
                         at[2], rt.describe(Value::object(mover)).c_str());
        }
        rt.call(mover, "Bump", {Value::object(pawn)});
        notify_bump(pawn, mover);
    }
    mover_contacts_ = mover_contacts_now_;
    place_bone_attachments();
    update_touching();
    update_zones();
    // Pairs that have moved apart can bump again.
    std::erase_if(bumped_, [&](const std::pair<Object*, Object*>& p) {
        if (prop(p.first, "bDeleteMe").as_bool() || prop(p.second, "bDeleteMe").as_bool()) return true;
        const unreal::Vec3 a = vec_of(prop(p.first, "Location")), b = vec_of(prop(p.second, "Location"));
        const float r = prop(p.first, "CollisionRadius").as_float() + prop(p.second, "CollisionRadius").as_float() + 1.0f;
        return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) > r * r;
    });
}

void World::tick(float dt) {
    if (!player_controller_class_) player_controller_class_ = rt.find_class("Engine", "PlayerController");
    if (level) {
        // Slow motion: the level's TimeDilation scales every tick.
        const float dilation = prop(level, "TimeDilation").as_float();
        if (dilation > 0) dt *= dilation;
        // Paused (Level.Pauser, set by GameInfo.SetPause) or players-only: as
        // Unreal's LEVELTICK_ViewportsOnly, game time stands still and only
        // the local player's controller gets PlayerTick (its input).
        if (prop(level, "Pauser").o || prop(level, "bPlayersOnly").as_bool()) {
            for (Object* a : std::vector<Object*>(actors))
                if (!prop(a, "bDeleteMe").as_bool() && player_controller_class_ && a->is_a(player_controller_class_) &&
                    prop(a, "Player").o)
                    rt.call(a, "PlayerTick", {Value::flt(dt)});
            return;
        }
    }
    rt.time += dt;
    if (level) prop(level, "TimeSeconds") = Value::flt(static_cast<float>(rt.time));
    tick_anims(dt);
    std::vector<Object*> now = actors;
    ticked_ = !ticked_;
    if (!controller_class_) controller_class_ = rt.find_class("Engine", "Controller");
    for (Object* a : now) {
        if (prop(a, "bDeleteMe").as_bool()) continue;
        // AController::Tick (KW Engine.dll) returns at once for a controller
        // in stasis: no Tick event, timers, state code or latent actions. A
        // cutscene puts the pawn's own controller there (KWCutController
        // sets PendingController.bStasis) until it hands the pawn back.
        // APlayerController::Tick is its own function and has no such check:
        // the player's controller keeps ticking, and with it the view
        // (PlayerCalcView follows the cutscene camera).
        if (controller_class_ && prop(a, "bStasis").as_bool() && a->is_a(controller_class_) &&
            !(player_controller_class_ && a->is_a(player_controller_class_)))
            continue;
        // The engine flips every actor's bTicked each frame (scripts compare it
        // to see whether something already happened this frame).
        prop(a, "bTicked") = Value::boolean(ticked_);
        rt.call(a, "Tick", {Value::flt(dt)});
        // A local player's controller gets PlayerTick (its input and movement).
        if (player_controller_class_ && a->is_a(player_controller_class_) && prop(a, "Player").o)
            rt.call(a, "PlayerTick", {Value::flt(dt)});
        // Timer
        Value& rate = prop(a, "TimerRate");
        if (rate.f > 0) {
            Value& counter = prop(a, "TimerCounter");
            counter.f += dt;
            if (counter.f >= rate.f) {
                if (prop(a, "bTimerLoop").as_bool())
                    counter.f -= rate.f;
                else
                    rate.f = 0;
                rt.call(a, "Timer", {});
            }
        }
        // LifeSpan
        Value& life = prop(a, "LifeSpan");
        if (life.f > 0) {
            life.f -= dt;
            if (life.f <= 0) {
                life.f = 0;
                rt.call(a, "Expired", {});
                destroy(a);
                continue;
            }
        }
        rt.run_state_code(a);
    }
    tick_physics(dt);
    tick_ai(dt);
    particles->tick(dt);
    fluids->tick(dt);
    update_lumos();
}

// KW Lumos surfaces, as Engine.dll works them out for each static mesh actor
// it draws (the function before UStaticMeshInstance drawing calls
// AActor::SetOpacity): LumosType's low bits are Lumos_Appear (1) or
// Lumos_Disappear (2), and bit 0x10 marks a surface the hero's Lumos has
// reached (hero bLumosOn, within fLumosRadius). The mark stays: from then on
// the surface fades by its distance from the hero over 0.8 fLumosRadius,
// Disappear down to 16/255 close by, Appear up to 200/255 close by. An Appear
// surface not yet reached is hidden (bHidden), and every Lumos surface is
// unhidden before that.
void World::update_lumos() {
    lumos_opacity.clear();
    Object* hero = level ? prop(level, "PlayerHeroActor").o : nullptr;
    if (!hero) return;
    constexpr int kDrawStaticMesh = 8;
    const Value& hero_at = prop(hero, "Location");
    for (Object* a : actors) {
        Value& type = prop(a, "LumosType");
        if ((type.as_int() & 0xff) == 0 || prop(a, "DrawType").as_int() != kDrawStaticMesh || prop(a, "bDeleteMe").as_bool())
            continue;
        const Value& at = prop(a, "Location");
        float d2 = 0;
        for (std::size_t i = 0; i < 3 && i < at.elems.size() && i < hero_at.elems.size(); ++i) {
            const float k = at.elems[i].as_float() - hero_at.elems[i].as_float();
            d2 += k * k;
        }
        const float d = std::sqrt(d2);
        const float radius = prop(hero, "fLumosRadius").as_float();
        int flags = type.as_int();
        if (prop(hero, "bLumosOn").as_bool() && d < radius) flags |= 0x10;
        type = Value::byte(static_cast<std::uint8_t>(flags));
        prop(a, "bHidden") = Value::boolean(false);
        if (!(flags & 0x10)) {
            if (flags & 1) prop(a, "bHidden") = Value::boolean(true);
            continue;
        }
        float t = d / (radius * 0.8f);
        if (!(t <= 1.0f)) t = 1.0f;
        int alpha = -1;
        if (flags & 2) alpha = std::max(static_cast<int>(t * 255.0f), 0x10);
        else if (flags & 1) alpha = std::clamp(static_cast<int>(255.0f - t * 255.0f), 0x10, 0xc8);
        if (alpha >= 0 && alpha != 0xff) lumos_opacity[a] = static_cast<float>(alpha) * (1.0f / 255.0f);
    }
}

// ---- Natives ----

namespace {

using Args = std::vector<Value*>;

World& W(Runtime& rt) { return *rt.world; }

float dist2(const Value& a, const Value& b) {
    float s = 0;
    for (std::size_t i = 0; i < 3 && i < a.elems.size() && i < b.elems.size(); ++i) {
        const float d = a.elems[i].as_float() - b.elems[i].as_float();
        s += d * d;
    }
    return s;
}

SoundRequest sound_request(Runtime& rt, Frame& f, Object* self, Args& a, bool owned) {
    SoundRequest q;
    q.actor = self;
    q.sound = a[0]->o;
    auto given = [&](int i) { return static_cast<std::size_t>(i) < a.size() && !(f.omitted & (std::uint64_t{1} << i)); };
    q.slot = given(1) ? a[1]->as_int() : 1;
    q.volume = given(2) ? a[2]->as_float() : rt.prop(self, "TransientSoundVolume").as_float();
    q.no_override = given(3) && a[3]->as_bool();
    q.radius = given(4) ? a[4]->as_float() : rt.prop(self, "TransientSoundRadius").as_float();
    q.pitch = given(5) ? a[5]->as_float() : rt.prop(self, "TransientSoundPitch").as_float();
    const bool attenuate = given(6) && a[6]->as_bool();
    q.no3d = given(7) && a[7]->as_bool();
    // APlayerController::ClientHearSound (KW Engine.dll 0x104d3800): a sound
    // played without Attenuate is heard flat (SF_No3D) only when No3D is set
    // or its actor is owned by the local player's view target (Harry's own
    // footsteps); anyone else's is a normal 3D sound, and ALAudio fades
    // every 3D sound with distance. Attenuate itself never turns fall-off off.
    if (!attenuate && !q.no3d && self && rt.world && W(rt).owned_by(self, W(rt).local_view_target()))
        q.no3d = true;
    q.attenuate = !q.no3d;
    (void)owned;
    return q;
}

Class* class_arg(const Value* v) { return v && v->o ? v->o->as_class : nullptr; }

}  // namespace

void register_engine_natives(Runtime& rt) {
    auto reg = [&](const char* cls, const char* name, NativeFn fn) { rt.register_native(cls, name, std::move(fn)); };
    auto iter = [&](const char* cls, const char* name, IteratorFn fn) { rt.register_iterator(cls, name, std::move(fn)); };
#define A(name) reg("Actor", #name, [&rt](Frame & f, Object * self, Args & a, Value & r)
#define USE (void)f, (void)self, (void)a, (void)r, (void)rt
    A(Spawn) {
        USE;
        if (!rt.world) return;
        const Value* loc = (f.omitted & 8) ? nullptr : a[3];
        const Value* rot = (f.omitted & 16) ? nullptr : a[4];
        r = Value::object(W(rt).spawn(class_arg(a[0]), (f.omitted & 2) ? nullptr : a[1]->o, (f.omitted & 4) ? 0 : a[2]->i, loc, rot, self));
    });
    A(Destroy) { USE; r = Value::boolean(rt.world ? W(rt).destroy(self) : false); });
    A(SetTimer) {
        USE;
        if (!rt.world) return;
        W(rt).prop(self, "TimerRate") = Value::flt(a[0]->f);
        W(rt).prop(self, "TimerCounter") = Value::flt(0);
        W(rt).prop(self, "bTimerLoop") = Value::boolean(a[1]->as_bool());
    });
    A(SetLocation) {
        USE;
        if (!rt.world) return;
        World& w = W(rt);
        // An actor that collides with the world must fit where it goes
        // (Unreal's FarMoveActor/FindSpot): nudged out of a wall, or refused.
        unreal::Vec3 spot = vec_of(*a[0]);
        static const bool log = std::getenv("LAPIFORS_MOVE_LOG") != nullptr;
        if (w.prop(self, "bCollideWorld").as_bool() && !w.find_spot(self, spot)) {
            if (log) std::fprintf(stderr, "move: SetLocation of %s to (%.0f %.0f %.0f) refused\n", rt.describe(Value::object(self)).c_str(), spot[0], spot[1], spot[2]);
            r = Value::boolean(false);
            return;
        }
        if (log && vec_of(*a[0]) != spot) std::fprintf(stderr, "move: SetLocation of %s nudged to (%.0f %.0f %.0f)\n", rt.describe(Value::object(self)).c_str(), spot[0], spot[1], spot[2]);
        Value& loc = w.prop(self, "Location");
        loc = *a[0];
        for (std::size_t i = 0; i < 3 && i < loc.elems.size(); ++i) loc.elems[i].f = spot[i];
        w.update_zone(self);
        w.touch_now(self);
        r = Value::boolean(true);
    });
    A(SetRotation) { USE; if (rt.world) W(rt).prop(self, "Rotation") = *a[0]; r = Value::boolean(true); });
    A(SetRelativeLocation) { USE; if (rt.world) W(rt).prop(self, "RelativeLocation") = *a[0]; r = Value::boolean(true); });
    A(SetRelativeRotation) { USE; if (rt.world) W(rt).prop(self, "RelativeRotation") = *a[0]; r = Value::boolean(true); });
    // Move and MoveSmooth are UE2's MoveActor: what is based on the actor moves with it.
    static constexpr auto move_and_carry = [](Runtime& rt, Object* self, const unreal::Vec3& delta, bool slide) {
        World& w = W(rt);
        const unreal::Vec3 before = vec_of(w.prop(self, "Location"));
        const bool ok = w.move_actor(self, delta, slide);
        const unreal::Vec3 after = vec_of(w.prop(self, "Location"));
        const unreal::Vec3 d{after[0] - before[0], after[1] - before[1], after[2] - before[2]};
        if ((d[0] != 0 || d[1] != 0 || d[2] != 0) && !w.is_mover(self)) w.carry_based(self, d);
        return ok;
    };
    A(Move) { USE; if (rt.world) r = Value::boolean(move_and_carry(rt, self, vec_of(*a[0]), false)); });
    A(MoveSmooth) { USE; if (rt.world) r = Value::boolean(move_and_carry(rt, self, vec_of(*a[0]), true)); });
    A(SetOwner) {
        USE;
        if (!rt.world) return;
        Value& owner = W(rt).prop(self, "Owner");
        if (owner.o) rt.call(owner.o, "LostChild", {Value::object(self)});
        owner = Value::object(a[0]->o);
        if (a[0]->o) rt.call(a[0]->o, "GainedChild", {Value::object(self)});
    });
    // SetBase(NewBase): Unreal's AActor::SetBase tells the old base
    // (Detach) and the new one (Attach), then the actor (BaseChange).
    A(SetBase) {
        USE;
        if (!rt.world) return;
        Value& base = W(rt).prop(self, "Base");
        Object* old = base.o;
        Object* now = a[0]->o == self ? nullptr : a[0]->o;
        if (old == now) return;
        if (old && !W(rt).prop(old, "bDeleteMe").as_bool()) rt.call(old, "Detach", {Value::object(self)});
        W(rt).prop(self, "Base") = Value::object(now);
        if (now && !W(rt).prop(now, "bDeleteMe").as_bool()) rt.call(now, "Attach", {Value::object(self)});
        rt.call(self, "BaseChange", {});
    });
    // UE2 AActor::setPhysics: walking (and None, spider, trailer, ladder)
    // keeps or finds a floor base; other physics leave their base. A pawn a
    // script sets falling (Ron starting a Retractum pull from a moving
    // platform) is no longer carried by the platform. Here only the moving
    // kinds (falling, swimming, flying, projectile, karma) let go, and never
    // an actor on a bone.
    A(SetPhysics) {
        USE;
        if (!rt.world) return;
        World& w = W(rt);
        const int now = a[0]->i;
        w.prop(self, "Physics") = Value::byte(static_cast<std::uint8_t>(now));
        const bool lets_go = now == 2 || now == 3 || now == 4 || now == 6 || now == 13 || now == 14;
        Value& base = w.prop(self, "Base");
        if (!lets_go || !base.o || w.prop(self, "AttachmentBone").i != 0) return;
        Object* old = base.o;
        if (!w.prop(old, "bDeleteMe").as_bool()) rt.call(old, "Detach", {Value::object(self)});
        w.prop(self, "Base") = Value::object(nullptr);
        rt.call(self, "BaseChange", {});
    });
    A(SetCollision) {
        USE;
        if (!rt.world) return;
        if (!(f.omitted & 1)) W(rt).prop(self, "bCollideActors") = Value::boolean(a[0]->as_bool());
        W(rt).colliders_changed();
        if (!(f.omitted & 2)) W(rt).prop(self, "bBlockActors") = Value::boolean(a[1]->as_bool());
        if (!(f.omitted & 4)) W(rt).prop(self, "bBlockPlayers") = Value::boolean(a[2]->as_bool());
        // Unreal touches and untouches inside the call, not a tick later.
        W(rt).touch_now(self);
    });
    A(SetCollisionSize) {
        USE;
        if (!rt.world) return;
        W(rt).prop(self, "CollisionRadius") = Value::flt(a[0]->f);
        W(rt).prop(self, "CollisionHeight") = Value::flt(a[1]->f);
        W(rt).colliders_changed();
        W(rt).touch_now(self);
        r = Value::boolean(true);
    });
    A(SetDrawScale) { USE; if (rt.world) W(rt).prop(self, "DrawScale") = Value::flt(a[0]->f); });
    A(SetDrawScale3D) { USE; if (rt.world) W(rt).prop(self, "DrawScale3D") = *a[0]; });
    A(SetDrawType) { USE; if (rt.world) W(rt).prop(self, "DrawType") = Value::byte(static_cast<std::uint8_t>(a[0]->i)); });
    A(SetStaticMesh) { USE; if (rt.world) W(rt).prop(self, "StaticMesh") = Value::object(a[0]->o); });
    A(LinkMesh) { USE; if (rt.world) W(rt).prop(self, "Mesh") = Value::object(a[0]->o); });
    A(SetOpacity) { USE; });
    // Tints the actor's skin (the game fades characters in and out with
    // its alpha): stored in SkinColorModifier, a Color; parts left out keep
    // their value.
    A(SetSkinColor) {
        USE;
        if (!rt.world) return;
        Class* actor_class = rt.find_class("Engine", "Actor");
        Property* prop = actor_class ? actor_class->find_property(intern("SkinColorModifier")) : nullptr;
        if (!prop || !prop->struct_type) return;
        Value& c = W(rt).prop(self, "SkinColorModifier");
        if (c.type != ValueType::Struct) {
            c = Value();
            c.type = ValueType::Struct;
        }
        const char* names[4] = {"R", "G", "B", "A"};
        for (int k = 0; k < 4; ++k) {
            if (f.omitted & (1u << k)) continue;
            Property* part = prop->struct_type->find_property(intern(names[k]));
            if (!part) continue;
            const auto slot = static_cast<std::size_t>(part->slot);
            if (c.elems.size() <= slot) c.elems.resize(slot + 1, Value::byte(0));
            c.elems[slot] = Value::byte(static_cast<std::uint8_t>(a[k]->as_int()));
        }
    });
    // Animation: one channel per actor, timed from the mesh's sequences.
    // PlayAnim/LoopAnim(Sequence, Rate, TweenTime, Channel). KW's Actor
    // fills what is left out from the actor's own defaults: fDefaultAnimRate,
    // fDefaultTweenTime and DefaultAnimChannel (salamanders animate on
    // channel 13, characters tween in over 0.2 s).
    static constexpr auto default_rate = [](Runtime& rt, Object* self) {
        const float d = rt.prop(self, "fDefaultAnimRate").as_float();
        return d > 0 ? d : 1.0f;
    };
    static constexpr auto default_tween = [](Runtime& rt, Object* self) {
        return std::max(0.0f, rt.prop(self, "fDefaultTweenTime").as_float());
    };
    static constexpr auto default_channel = [](Runtime& rt, Object* self) { return rt.prop(self, "DefaultAnimChannel").as_int(); };
    A(PlayAnim) {
        USE;
        const float rate = (f.omitted & 2) ? default_rate(rt, self) : a[1]->as_float();
        const float tween = (f.omitted & 4) ? default_tween(rt, self) : a[2]->as_float();
        const int channel = (f.omitted & 8) ? default_channel(rt, self) : a[3]->as_int();
        r = Value::boolean(rt.world && W(rt).play_anim(self, a[0]->i, rate, false, channel, tween));
    });
    A(LoopAnim) {
        USE;
        const float rate = (f.omitted & 2) ? default_rate(rt, self) : a[1]->as_float();
        const float tween = (f.omitted & 4) ? default_tween(rt, self) : a[2]->as_float();
        const int channel = (f.omitted & 8) ? default_channel(rt, self) : a[3]->as_int();
        r = Value::boolean(rt.world && W(rt).play_anim(self, a[0]->i, rate, true, channel, tween));
    });
    A(GetAnimSequence) {
        USE;
        if (!rt.world) return;
        // GetAnimSequence(optional Channel): casting checks its own channel.
        const int channel = (f.omitted & 1) || a.empty() ? 0 : a[0]->as_int();
        const World::Anim* an = W(rt).anim(self, channel);
        r = Value::name(an ? an->sequence : 0);
    });
    // GetAnimNumFrames(optional Channel): the playing sequence's frame count.
    A(GetAnimNumFrames) {
        USE;
        r = Value::flt(0);
        if (!rt.world) return;
        const int channel = (f.omitted & 1) || a.empty() ? 0 : a[0]->as_int();
        const World::Anim* an = W(rt).anim(self, channel);
        if (!an) return;
        r = Value::flt(W(rt).sequence_frames(W(rt).prop(self, "Mesh").o, an->sequence));
    });
    // TweenAnim(Sequence, Time, Channel).
    A(TweenAnim) {
        USE;
        const int channel = (f.omitted & 4) || a.size() < 3 ? default_channel(rt, self) : a[2]->as_int();
        if (rt.world) W(rt).tween_anim(self, static_cast<NameId>(a[0]->i), a[1]->as_float(), channel);
        r = Value::boolean(true);
    });
    // Latent: the state code waits until the animation ends; the channel
    // left out is the actor's DefaultAnimChannel, where PlayFX played
    // (a salamander's Spawning state waits on channel 13 this way).
    A(FinishAnim) {
        USE;
        if (rt.world) W(rt).finish_anim(self, (f.omitted & 1) || a.empty() ? default_channel(rt, self) : a[0]->as_int());
    });
    A(FinishInterpolation) { USE; if (rt.world) W(rt).wait_for_interpolation(self); });
    // KW's PersistentStore keeps saved values as parallel Keys and Values
    // arrays: FindSlot gives a key's index (-1 if none), CreateSlot finds or
    // adds it.
    auto store_slot = [&rt](Object* self, const std::string& key, bool create) {
        Value& keys = rt.prop(self, "Keys");
        Value& values = rt.prop(self, "Values");
        for (std::size_t i = 0; i < keys.elems.size(); ++i)
            if (iequals(keys.elems[i].s, key)) return static_cast<int>(i);
        if (!create || keys.type != ValueType::Array) return -1;
        keys.elems.push_back(Value::string(key));
        if (values.type == ValueType::Array)
            while (values.elems.size() < keys.elems.size()) values.elems.push_back(Value::string(""));
        return static_cast<int>(keys.elems.size() - 1);
    };
    reg("PersistentStore", "FindSlot", [store_slot](Frame&, Object* self, Args& a, Value& r) { r = Value::integer(store_slot(self, a[0]->s, false)); });
    reg("PersistentStore", "CreateSlot", [store_slot](Frame&, Object* self, Args& a, Value& r) { r = Value::integer(store_slot(self, a[0]->s, true)); });
    reg("Mover", "GetMoverCollision", [&rt](Frame& f, Object* self, Args& a, Value& r) {
        USE;
        unreal::Vec3 lo{}, hi{};
        if (!rt.world || !W(rt).mover_bounds(self, lo, hi)) {
            lo = hi = vec_of(W(rt).prop(self, "Location"));
        }
        set_vec(*a[0], lo);
        set_vec(*a[1], hi);
    });
    A(IsAnimating) {
        USE;
        if (!rt.world) return;
        const int channel = (f.omitted & 1) || a.empty() ? 0 : a[0]->as_int();
        const World::Anim* an = W(rt).anim(self, channel);
        r = Value::boolean(an && an->playing);
    });
    // HasAnim(Sequence): whether the actor's mesh (or an animation set linked
    // to it) has the sequence. None is never an animation: KWPawn's
    // ChangeAnimation picks RunAnims[0] over the default MovementAnims only
    // when HasAnim says so, and Harry's RunAnims are None. An actor with no
    // readable animation set is taken to have any named sequence.
    A(HasAnim) {
        USE;
        if (!rt.world) return;
        const NameId seq = static_cast<NameId>(a[0]->i);
        if (!seq) {
            r = Value::boolean(false);
            return;
        }
        World& w = W(rt);
        if (w.find_sequence(self, seq)) {
            r = Value::boolean(true);
            return;
        }
        Object* mesh = w.prop(self, "Mesh").o;
        r = Value::boolean(!w.mesh_has_sequences(mesh));
    });
    A(StopAnimating) {
        USE;
        if (!rt.world) return;
        W(rt).anims.erase(self);
        std::erase_if(W(rt).channel_anims, [self](const auto& e) { return e.first.first == self; });
    });
    // AnimBlendParams(Stage, BlendAlpha, InTime, OutTime, BoneName, bGlobalPose):
    // how channel Stage blends over the channels below it.
    A(AnimBlendParams) {
        USE;
        if (!rt.world || a[0]->as_int() <= 0) return;
        World::ChannelBlend& b = W(rt).channel_blends[{self, a[0]->as_int()}];
        b.alpha = std::clamp((f.omitted & 2) ? 0.0f : a[1]->as_float(), 0.0f, 1.0f);
        b.bone = (f.omitted & 16) ? 0 : static_cast<NameId>(a[4]->i);
        b.rate = 0;
        b.target = b.alpha;
    });
    // AnimBlendToAlpha(Stage, TargetAlpha, TimeInterval): fades a channel's weight.
    A(AnimBlendToAlpha) {
        USE;
        if (!rt.world || a[0]->as_int() <= 0) return;
        World::ChannelBlend& b = W(rt).channel_blends[{self, a[0]->as_int()}];
        b.target = std::clamp(a[1]->as_float(), 0.0f, 1.0f);
        const float time = a[2]->as_float();
        if (time <= 0) {
            b.alpha = b.target;
            b.rate = 0;
        } else {
            b.rate = (b.target - b.alpha) / time;
        }
    });
    A(GetAnimParams) {
        USE;
        *a[1] = Value::name(0);
        *a[2] = Value::flt(0);
        *a[3] = Value::flt(0);
        if (!rt.world) return;
        const World::Anim* an = W(rt).anim(self, a[0]->as_int());
        if (!an) return;
        *a[1] = Value::name(an->sequence);
        *a[2] = Value::flt(an->frame);
        *a[3] = Value::flt(an->playing ? an->rate : 0);
    });
    A(AnimIsInGroup) { USE; r = Value::boolean(rt.world && W(rt).anim_in_group(self, a[0]->as_int(), static_cast<NameId>(a[1]->i))); });
    A(EnableChannelNotify) { USE; });
    // GetAnimTime(optional Channel): how far the channel's sequence has
    // played, as a fraction (KW's climbing waits for GetAnimTime() > 0.85).
    A(GetAnimTime) {
        USE;
        r = Value::flt(0);
        if (!rt.world) return;
        const World::Anim* an = W(rt).anim(self, (f.omitted & 1) || a.empty() ? 0 : a[0]->as_int());
        if (an) r = Value::flt(an->frame);
    });
    // FreezeAnimAt(Time, optional Channel): holds the channel at a fraction
    // (casting freezes its arm pose there while it blends out).
    A(FreezeAnimAt) {
        USE;
        if (!rt.world) return;
        World::Anim* an = W(rt).anim(self, (f.omitted & 2) || a.size() < 2 ? 0 : a[1]->as_int());
        if (!an) return;
        an->frame = std::clamp(a[0]->as_float(), 0.0f, 1.0f);
        an->tween = 0;
        an->playing = false;
    });
    // Frames of the playing sequence: `frames` for the channel's anim.
    auto anim_frames = [&rt](Object* self, const World::Anim& an) {
        const float n = W(rt).sequence_frames(W(rt).prop(self, "Mesh").o, an.sequence);
        return n > 0 ? n : 1.0f;
    };
    // SetAnimFrame(Frame, Channel, UnitFlag): moves the channel's sequence to
    // a point, a fraction 0..1 (UnitFlag 0) or a frame number (1).
    reg("Actor", "SetAnimFrame", [&rt, anim_frames](Frame& f, Object* self, Args& a, Value&) {
        if (!rt.world) return;
        World::Anim* an = W(rt).anim(self, (f.omitted & 2) ? 0 : a[1]->as_int());
        if (!an) return;
        float v = a[0]->as_float();
        if (!(f.omitted & 4) && a[2]->as_int() == 1) v /= anim_frames(self, *an);
        an->frame = std::clamp(v, 0.0f, 1.0f);
        an->tween = 0;  // a frame set directly ends any tween (Unreal tweens below frame 0)
    });
    // SetAnimTime(Time, Channel): the same, as a fraction.
    reg("Actor", "SetAnimTime", [&rt](Frame& f, Object* self, Args& a, Value&) {
        if (!rt.world) return;
        if (World::Anim* an = W(rt).anim(self, (f.omitted & 2) ? 0 : a[1]->as_int())) {
            an->frame = std::clamp(a[0]->as_float(), 0.0f, 1.0f);
            an->tween = 0;
        }
    });
    // GetAnimFrame(Channel): the frame the sequence is at (0..its frame count).
    reg("Actor", "GetAnimFrame", [&rt, anim_frames](Frame& f, Object* self, Args& a, Value& r) {
        r = Value::flt(0);
        if (!rt.world) return;
        if (const World::Anim* an = W(rt).anim(self, (f.omitted & 1) || a.empty() ? 0 : a[0]->as_int()))
            r = Value::flt(an->frame * anim_frames(self, *an));
    });
    // GetAnimRate/SetAnimRate(Channel): the speed in frames per second (0:
    // not playing).
    reg("Actor", "GetAnimRate", [&rt, anim_frames](Frame& f, Object* self, Args& a, Value& r) {
        r = Value::flt(0);
        if (!rt.world) return;
        if (const World::Anim* an = W(rt).anim(self, (f.omitted & 1) || a.empty() ? 0 : a[0]->as_int()); an && an->playing)
            r = Value::flt(an->rate * anim_frames(self, *an));
    });
    reg("Actor", "SetAnimRate", [&rt, anim_frames](Frame& f, Object* self, Args& a, Value&) {
        if (!rt.world) return;
        if (World::Anim* an = W(rt).anim(self, (f.omitted & 2) ? 0 : a[1]->as_int())) an->rate = a[0]->as_float() / anim_frames(self, *an);
    });
    A(LockRootMotion) { USE; });
    // AttachToBone(Attachment, BoneName): the attachment rides on this actor's
    // bone. Its Base and AttachmentBone record it: the renderer draws it at the
    // posed bone (plus RelativeLocation/RelativeRotation). Bones are not posed
    // here, so for scripts it is held at a hand's place in front of the actor
    // (World::place_bone_attachments).
    A(AttachToBone) {
        USE;
        r = Value::boolean(false);
        if (!rt.world || !a[0]->o || a[0]->o == self) return;
        W(rt).bone_attachments[a[0]->o] = self;
        W(rt).prop(a[0]->o, "Base") = Value::object(self);
        W(rt).prop(a[0]->o, "AttachmentBone") = Value::name(static_cast<NameId>(a[1]->i));
        W(rt).place_bone_attachments();
        r = Value::boolean(true);
    });
    // SetBoneRotation(BoneName, BoneTurn, Space, Alpha): the bone turns by
    // BoneTurn in its own space on top of its animation, weighted by Alpha
    // (KW's head look turns heads toward what a character looks at). A zero
    // turn or alpha takes the turn away.
    A(SetBoneRotation) {
        USE;
        r = Value::boolean(false);
        if (!rt.world || a.size() < 2 || !a[0]->i) return;
        World::BoneTurn turn;
        if (a[1]->elems.size() >= 3) {
            turn.pitch = a[1]->elems[0].as_int();
            turn.yaw = a[1]->elems[1].as_int();
            turn.roll = a[1]->elems[2].as_int();
        }
        turn.alpha = a.size() > 3 && !(f.omitted & 8) ? a[3]->as_float() : 1.0f;
        const std::pair<Object*, NameId> key{self, static_cast<NameId>(a[0]->i)};
        if (turn.alpha <= 0 || (turn.pitch == 0 && turn.yaw == 0 && turn.roll == 0)) W(rt).bone_turns.erase(key);
        else W(rt).bone_turns[key] = turn;
        W(rt).forget_bone_pose(self);  // bone queries this tick see the turn
        r = Value::boolean(true);
    });
    A(DetachFromBone) {
        USE;
        if (rt.world && a[0]->o && W(rt).bone_attachments.erase(a[0]->o)) {
            W(rt).prop(a[0]->o, "Base") = Value::object(nullptr);
            W(rt).prop(a[0]->o, "AttachmentBone") = Value::name(0);
        }
        r = Value::boolean(true);
    });
    // PlaySound(Sound, Slot, Volume, bNoOverride, Radius, Pitch, Attenuate,
    // No3D): arguments left out take the actor's TransientSound* defaults
    // (SLOT_Misc for the slot).
    A(PlaySound) {
        USE;
        if (rt.world && a[0]->o) W(rt).start_speech(self, a[0]->o);
        if (rt.play_sound && a[0]->o) rt.play_sound(sound_request(rt, f, self, a, false));
    });
    A(PlayOwnedSound) {
        USE;
        if (rt.world && a[0]->o) W(rt).start_speech(self, a[0]->o);
        if (rt.play_sound && a[0]->o) rt.play_sound(sound_request(rt, f, self, a, true));
    });
    // KW: StopSound(optional Sound) stops the actor's sounds (that one, or all).
    A(StopSound) {
        USE;
        if (rt.world) {
            auto it = W(rt).speech.find(self);
            if (it != W(rt).speech.end() && (a.empty() || (f.omitted & 1) || !a[0]->o || a[0]->o == it->second.sound))
                W(rt).speech.erase(it);
        }
        if (rt.stop_sound) rt.stop_sound(self, a.empty() || (f.omitted & 1) ? nullptr : a[0]->o);
    });
    // PlayMusic(Song, FadeInTime, optional bLoop, optional bStab). Without
    // bLoop the song loops (level music is started that way); a stab plays
    // over the current song instead of replacing it.
    A(PlayMusic) {
        USE;
        const bool loop = (f.omitted & 4) ? true : a[2]->as_bool();
        const bool stab = (f.omitted & 8) ? false : a[3]->as_bool();
        r = Value::integer(rt.play_music ? rt.play_music(a[0]->s, std::max(0.0f, a[1]->as_float()), loop, stab) : 0);
    });
    A(StopMusic) {
        USE;
        if (rt.stop_music) rt.stop_music(a[0]->as_int(), std::max(0.0f, a[1]->as_float()));
    });
    A(StopAllMusic) {
        USE;
        if (rt.stop_all_music) rt.stop_all_music(std::max(0.0f, a[0]->as_float()));
    });
    A(GetSoundDuration) {
        USE;
        const float d = rt.sound_duration && a[0]->o ? rt.sound_duration(a[0]->o) : 0.0f;
        r = Value::flt(d > 0 ? d : 1.0f);
    });
    // World queries: zero-extent line traces against the level's BSP (actors
    // and extents are not collided with yet).
    A(Trace) {
        USE;
        // Trace(out HitLocation, out HitNormal, End, optional Start, ...)
        const Value& end = *a[2];
        const Value start = (f.omitted & 8) ? W(rt).prop(self, "Location") : *a[3];
        r = Value::object(nullptr);
        *a[0] = end;
        if (!rt.world || !W(rt).model || start.elems.size() < 3 || end.elems.size() < 3) return;
        const unreal::Vec3 s3{start.elems[0].as_float(), start.elems[1].as_float(), start.elems[2].as_float()};
        const unreal::Vec3 e3{end.elems[0].as_float(), end.elems[1].as_float(), end.elems[2].as_float()};
        // optional Extent (a[5]): a box swept along the line.
        unreal::Vec3 extent{0, 0, 0};
        if (a.size() > 5 && !(f.omitted & 32) && a[5]->elems.size() >= 3)
            extent = {std::fabs(a[5]->elems[0].as_float()), std::fabs(a[5]->elems[1].as_float()), std::fabs(a[5]->elems[2].as_float())};
        Object* mover = nullptr;
        if (auto hit = W(rt).trace_extent(s3, e3, extent, &mover)) {
            for (std::size_t k = 0; k < 3; ++k) {
                a[0]->elems[k] = Value::flt(hit->location[k]);
                if (a[1]->elems.size() >= 3) a[1]->elems[k] = Value::flt(hit->normal[k]);
            }
            r = Value::object(mover ? mover : W(rt).level);  // the world is hit as the LevelInfo
            // optional out Material: what the surface is made of (MaterialType).
            if (a.size() > 6 && !(f.omitted & 64) && !mover) *a[6] = Value::object(W(rt).hit_material(*hit));
        }
    });
    A(FastTrace) {
        USE;
        // FastTrace(End, optional Start): true when nothing is in the way.
        const Value& end = *a[0];
        const Value start = (f.omitted & 2) ? W(rt).prop(self, "Location") : *a[1];
        r = Value::boolean(true);
        if (!rt.world || !W(rt).model || start.elems.size() < 3 || end.elems.size() < 3) return;
        const unreal::Vec3 s3{start.elems[0].as_float(), start.elems[1].as_float(), start.elems[2].as_float()};
        const unreal::Vec3 e3{end.elems[0].as_float(), end.elems[1].as_float(), end.elems[2].as_float()};
        r = Value::boolean(!W(rt).trace(s3, e3));
    });
    A(MakeNoise) { USE; });
    A(OnlyAffectPawns) { USE; });
    A(ConsoleCommand) { USE; r = Value::string(rt.console_command ? rt.console_command(a[0]->s) : ""); });
    A(GetRenderBoundingSphere) {
        USE;
        if (!rt.world) return;
        r = W(rt).prop(self, "Location");
        if (r.elems.size() == 3) r.elems.push_back(Value::flt(W(rt).prop(self, "CollisionRadius").f));
    });
    // Sleep is latent: like every latent function it gives up the rest of
    // the tick, even for 0 seconds (UE2 polls it from the next tick on).
    A(Sleep) { USE; self->sleep_until = std::nextafter(rt.time + std::max(0.0f, a[0]->f), 1e300); });
    A(GetMapName) { USE; r = Value::string(rt.world ? W(rt).map_name : ""); });
    A(GetURLMap) { USE; r = Value::string(rt.world ? W(rt).map_name : ""); });
    A(Error) { USE; if (rt.log) rt.log("ScriptError: " + a[0]->s); });
    A(Clock) { USE; });
    A(UnClock) { USE; });
    A(SaveGameExists) {
        USE;
        std::error_code ec;
        save_files_settled();
        r = Value::boolean(!rt.save_dir.empty() && std::filesystem::is_regular_file(rt.save_file(a[0]->as_int()), ec));
    });
    // AddNotify(AnimSet, Sequence, Frame, EventName)
    A(AddNotify) {
        USE;
        if (!rt.world) return;
        World::AnimNotifyEntry e;
        e.sequence = a[1]->i;
        e.frame = std::max(0.0f, a[2]->as_float());
        e.event = a[3]->i;
        if (e.sequence && e.event) W(rt).add_anim_notify(self, e);
    });
    A(StopFeedbackEffect) { USE; });
    A(PlayFeedbackEffect) { USE; });
    A(ForceFeedbackSupported) { USE; r = Value::boolean(false); });
    // LinkSkelAnim(Anim, optional NewMesh): more sequences for the actor.
    A(LinkSkelAnim) {
        USE;
        Object* set = a[0]->o;
        if (!rt.world || !set) return;
        auto& sets = W(rt).linked_anims[self];
        if (std::find(sets.begin(), sets.end(), set) == sets.end()) sets.push_back(set);
    });
    // GetAnimObjectByName(Sequence): the linked animation set that has it.
    A(GetAnimObjectByName) {
        USE;
        if (!rt.world) return;
        auto l = W(rt).linked_anims.find(self);
        if (l == W(rt).linked_anims.end()) return;
        const std::string key = to_lower(name_text(a[0]->i));
        for (Object* set : l->second)
            if (W(rt).anim_set_sequences(set).count(key)) {
                r = Value::object(set);
                return;
            }
    });
    A(AddNotifyObj) {
        USE;
        if (rt.world) W(rt).add_notify_object(self, a[0]->o);
    });
#undef A
    reg("Controller", "AddController", [&rt](Frame&, Object* self, Args&, Value&) {
        if (!rt.world || !W(rt).level) return;
        W(rt).prop(self, "nextController") = W(rt).prop(W(rt).level, "ControllerList");
        W(rt).prop(W(rt).level, "ControllerList") = Value::object(self);
    });
    reg("Controller", "RemoveController", [&rt](Frame&, Object* self, Args&, Value&) {
        if (!rt.world || !W(rt).level) return;
        Value* link = &W(rt).prop(W(rt).level, "ControllerList");
        for (int guard = 0; link->o && guard < 100000; ++guard) {
            if (link->o == self) {
                *link = W(rt).prop(self, "nextController");
                return;
            }
            link = &W(rt).prop(link->o, "nextController");
        }
    });
    reg("Pawn", "AddPawn", [&rt](Frame&, Object* self, Args&, Value&) {
        if (!rt.world || !W(rt).level) return;
        W(rt).prop(self, "nextPawn") = W(rt).prop(W(rt).level, "PawnList");
        W(rt).prop(W(rt).level, "PawnList") = Value::object(self);
    });
    reg("Pawn", "RemovePawn", [&rt](Frame&, Object* self, Args&, Value&) {
        if (!rt.world || !W(rt).level) return;
        Value* link = &W(rt).prop(W(rt).level, "PawnList");
        for (int guard = 0; link->o && guard < 100000; ++guard) {
            if (link->o == self) {
                *link = W(rt).prop(self, "nextPawn");
                return;
            }
            link = &W(rt).prop(link->o, "nextPawn");
        }
    });
    reg("PlayerController", "ConsoleCommand", [&rt](Frame&, Object*, Args& a, Value& r) {
        r = Value::string(rt.console_command ? rt.console_command(a[0]->s) : "");
    });
    // KW's tint for skinned actors (salamanders' random colours, faded
    // actors): sets SkinColorModifier's members; an omitted one keeps its value.
    reg("Actor", "SetSkinColor", [&rt](Frame& f, Object* self, Args& a, Value&) {
        if (!self || !self->cls) return;
        Property* p = self->cls->find_property(intern("SkinColorModifier"));
        if (!p || !p->struct_type) return;
        Value& c = rt.prop(self, "SkinColorModifier");
        const char* members[] = {"R", "G", "B", "A"};
        for (std::size_t i = 0; i < 4 && i < a.size(); ++i) {
            if (f.omitted & (std::uint64_t{1} << i)) continue;
            const Property* m = p->struct_type->find_property(intern(members[i]));
            if (m && static_cast<std::size_t>(m->slot) < c.elems.size())
                c.elems[static_cast<std::size_t>(m->slot)] = Value::byte(static_cast<std::uint8_t>(a[i]->as_int()));
        }
    });
    register_particle_natives(rt);
    register_fluid_natives(rt);
    // A Matinee scene lasts as long as its actions together.
    reg("SceneManager", "GetTotalSceneTime", [&rt](Frame&, Object* self, Args&, Value& r) {
        float total = 0;
        for (const Value& action : rt.prop(self, "Actions").elems) total += rt.prop(action.o, "Duration").as_float();
        r = Value::flt(total);
    });
    reg("Projector", "AttachProjector", [](Frame&, Object*, Args&, Value&) {});
    reg("Projector", "DetachProjector", [](Frame&, Object*, Args&, Value&) {});
    reg("Projector", "AbandonProjector", [](Frame&, Object*, Args&, Value&) {});
    reg("Projector", "AttachActor", [](Frame&, Object*, Args&, Value&) {});
    reg("Projector", "DetachActor", [](Frame&, Object*, Args&, Value&) {});
    reg("PlayerController", "SetViewTarget", [&rt](Frame&, Object* self, Args& a, Value&) {
        if (rt.world) W(rt).prop(self, "ViewTarget") = Value::object(a[0]->o);
    });
    register_navigation_natives(rt);
    register_volume_natives(rt);
    register_bone_natives(rt);
    reg("LevelInfo", "IsEntry", [&rt](Frame&, Object*, Args&, Value& r) {
        r = Value::boolean(rt.world && iequals(W(rt).map_name, "Entry"));
    });
    reg("LevelInfo", "GetLocalURL", [&rt](Frame&, Object*, Args&, Value& r) {
        r = Value::string(rt.world ? W(rt).map_name : "");
    });
    // The advanced options' actor detail: UE2 stores the new DetailMode and
    // tells the game (GameInfo.DetailChange removes or restores the
    // bHighDetail/bSuperHighDetail actors).
    reg("LevelInfo", "DetailChange", [&rt](Frame&, Object* self, Args& a, Value&) {
        if (!self) return;
        rt.prop(self, "DetailMode") = Value::byte(static_cast<std::uint8_t>(a[0]->as_int()));
        if (Object* game = rt.prop(self, "Game").o) rt.call(game, "DetailChange", {});
    });
    reg("LevelInfo", "IsSoftwareRendering", [](Frame&, Object*, Args&, Value& r) { r = Value::boolean(false); });
    reg("LevelInfo", "IsDemoBuild", [](Frame&, Object*, Args&, Value& r) { r = Value::boolean(false); });

    // Iterators
    auto actors_of = [&rt](Args& a, auto&& keep) {
        std::vector<std::vector<Value>> out;
        if (!rt.world) return out;
        Class* base = class_arg(a[0]);
        for (Object* x : W(rt).actors) {
            if (base && !x->is_a(base)) continue;  // the cheaper test first
            if (W(rt).prop(x, "bDeleteMe").as_bool()) continue;
            if (!keep(x)) continue;
            std::vector<Value> step(a.size());
            step[1] = Value::object(x);
            out.push_back(std::move(step));
        }
        return out;
    };
    iter("Actor", "AllActors", [actors_of, &rt](Frame& f, Object*, Args& a) {
        const NameId tag = (f.omitted & 4) ? 0 : a[2]->i;
        return actors_of(a, [&](Object* x) { return !tag || W(rt).prop(x, "Tag").i == tag; });
    });
    iter("Actor", "DynamicActors", [actors_of, &rt](Frame& f, Object*, Args& a) {
        const NameId tag = (f.omitted & 4) ? 0 : a[2]->i;
        return actors_of(a, [&](Object* x) { return !W(rt).prop(x, "bStatic").as_bool() && (!tag || W(rt).prop(x, "Tag").i == tag); });
    });
    iter("Actor", "ChildActors", [actors_of, &rt](Frame&, Object* self, Args& a) {
        return actors_of(a, [&](Object* x) { return W(rt).prop(x, "Owner").o == self; });
    });
    iter("Actor", "BasedActors", [actors_of, &rt](Frame&, Object* self, Args& a) {
        return actors_of(a, [&](Object* x) { return W(rt).prop(x, "Base").o == self; });
    });
    iter("Actor", "TouchingActors", [actors_of, &rt](Frame&, Object* self, Args& a) {
        return actors_of(a, [&](Object* x) {
            return W(rt).touching(self, x);
        });
    });
    // TraceActors(BaseClass, out Actor, out HitLoc, out HitNorm, End, optional
    // Start, optional Extent): every colliding actor the line meets, nearest
    // first, then the level's geometry (as the LevelInfo, or a mover) where it
    // stops (traces.cpp). The camera uses it to stay out of walls, the spell
    // cursor to find what Harry aims at.
    iter("Actor", "TraceActors", [&rt](Frame& f, Object* self, Args& a) {
        std::vector<std::vector<Value>> out;
        if (!rt.world || !W(rt).level || a.size() < 5) return out;
        const Value& end = *a[4];
        const Value start = (f.omitted & 32) || a.size() < 6 ? W(rt).prop(self, "Location") : *a[5];
        if (start.elems.size() < 3 || end.elems.size() < 3) return out;
        Class* base = class_arg(a[0]);
        const unreal::Vec3 extent = (f.omitted & 64) || a.size() < 7 ? unreal::Vec3{} : vec_of(*a[6]);
        for (const auto& hit : W(rt).trace_actors(vec_of(start), vec_of(end), extent, self)) {
            if (base && !hit.actor->is_a(base)) continue;
            std::vector<Value> step(a.size());
            step[1] = Value::object(hit.actor);
            step[2] = end;
            step[3] = end;
            set_vec(step[2], hit.location);
            set_vec(step[3], hit.normal);
            out.push_back(std::move(step));
        }
        return out;
    });
    for (const char* name : {"RadiusActors", "VisibleActors", "VisibleCollidingActors", "CollidingActors"}) {
        iter("Actor", name, [actors_of, &rt](Frame& f, Object* self, Args& a) {
            const float radius = a[2]->f;
            const Value centre = (f.omitted & 8) || a.size() < 4 ? W(rt).prop(self, "Location") : *a[3];
            return actors_of(a, [&](Object* x) { return dist2(W(rt).prop(x, "Location"), centre) <= radius * radius; });
        });
    }
#undef USE
}

}  // namespace lapifors::vm
