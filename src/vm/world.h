#pragma once

// A running level: its actors, the game time, timers and the per-frame tick,
// plus the native functions of Engine's Actor-side classes that need them.

#include <filesystem>
#include <map>
#include <unordered_map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "unreal/model.h"
#include "unreal/sound.h"
#include "unreal/tri_collision.h"

#include "vm/runtime.h"
#include "render/types.h"

namespace lapifors::scene {
struct ActorModel;
}

namespace lapifors::vm {

class ParticleSystem;
class FluidSystem;

// Unreal's fixedTurn (rotator units): toward desired the short way, at most delta.
int fixed_turn(int current, int desired, int delta);

// KW's Actor.CollideType comment says CT_Cylinder uses CollisionWidth "as
// vertical offset", but the maps show no offset in use: chest spawners
// (CollisionWidth 32) are placed with their cylinder bottom on the floor,
// and the editor's saved ColLocation equals Location for them. The
// cylinder's middle is the actor's Location. (CT_Box, 1, uses
// CollisionWidth as the box's half size on Y.)
inline float cylinder_drop(Runtime&, Object*) { return 0.0f; }

// Saves are compressed and written on a background thread, one after
// another, in the order made. Anything that reads, copies or deletes a save
// file first calls save_files_settled(), which waits for that work and
// returns its errors (empty if none). queue_save_file_work adds a job to
// run after the writes before it (copying one save to another slot); a job
// returns an error, or nothing.
std::vector<std::string> save_files_settled();
void queue_save_file_work(std::function<std::string()> job);

struct World {
    explicit World(Runtime& r);

    Runtime& rt;
    std::vector<Object*> actors;  // live actors, in spawn order
    Object* level = nullptr;      // the LevelInfo
    Object* game = nullptr;       // the GameInfo
    std::string map_name;         // e.g. "HP_Preamble"
    Class* actor_class = nullptr;
    Object* world_info = nullptr;  // Level.WorldInfo, kept across levels
    std::optional<unreal::Model> model;  // the level's BSP, for collision
    unreal::TriangleCollision mesh_collision;  // its static meshes and terrain
    // The first hit of a segment against the BSP, the mesh collision and the
    // movers where they are now; `hit_actor` gets the mover hit (nullptr for
    // the level's own geometry).
    std::optional<unreal::BspHit> trace(const unreal::Vec3& start, const unreal::Vec3& end, Object** hit_actor = nullptr) const;
    // A box (half sizes `extent`) swept from start to end: the hit's location
    // is where the box's centre stops (Unreal's Trace with an Extent).
    std::optional<unreal::BspHit> trace_extent(const unreal::Vec3& start, const unreal::Vec3& end, const unreal::Vec3& extent,
                                               Object** hit_actor = nullptr) const;
    // Everything a segment (grown by an extent) meets, nearest first: actors'
    // collision cylinders, then the level (as the LevelInfo, or the mover it
    // hit), where tracing stops. `source` is left out.
    struct ActorHit {
        Object* actor = nullptr;
        float time = 1;
        unreal::Vec3 location{}, normal{};
    };
    std::vector<ActorHit> trace_actors(const unreal::Vec3& start, const unreal::Vec3& end, const unreal::Vec3& extent,
                                       Object* source);
    // The same against the level's own geometry only (BSP, meshes, terrain).
    std::optional<unreal::BspHit> trace_level(const unreal::Vec3& start, const unreal::Vec3& end) const;
    // Whether two actors' collision cylinders overlap (as of the last tick).
    bool touching(Object* a, Object* b) const { return touching_.count(a < b ? std::make_pair(a, b) : std::make_pair(b, a)) > 0; }
    // The material a trace hit (a static mesh section's or BSP surface's), if known.
    Object* hit_material(const unreal::BspHit& hit);
    bool begun_play = false;       // spawning runs begin-play events only after this


    // Loads a map's actors from its package and starts play (BeginPlay events).
    // `options` is the URL's options ("?Name=Harry?GameState=..."), for InitGame.
    bool load_map(const std::filesystem::path& map, std::string& error, const std::string& options = "");
    // Saved games (save_game.cpp): the whole level as it is now (its actors and
    // every object they refer to, their states and state code, animations),
    // written to a file. Objects that belong to the engine rather than the
    // level (the viewport, console, menus) are written as names from
    // `engine_objects` and found again by those names when loading.
    // The level is read at once; compressing and writing the file happen in
    // the background (see save_files_settled).
    bool save_game(const std::filesystem::path& file, const std::map<Object*, std::string>& engine_objects, std::string& error);
    // Restores a saved level into this (new, empty) World: the map is read
    // afresh from `maps_dir` and its objects take the saved values; then
    // every actor gets PostLoadGame(true).
    bool load_game(const std::filesystem::path& file, const std::filesystem::path& maps_dir,
                   const std::map<std::string, Object*>& engine_objects, std::string& error);
    // Advances time: timers, Tick events and state code.
    void tick(float dt);

    void default_label(Object* a);
    Object* spawn(Class* cls, Object* owner, NameId tag, const Value* location, const Value* rotation, Object* spawner);
    Object* default_physics_volume();
    bool destroy(Object* actor);

    // An actor's main animation channel: which sequence plays and how far it
    // has got (0..1), at what rate (sequences per second).
    struct Anim {
        NameId sequence = 0;
        float frame = 0, rate = 0;
        bool looping = false, playing = false;
        float tween = 0;  // seconds of blending in left before frame 0 plays (PlayAnim/TweenAnim TweenTime)
    };
    std::map<Object*, Anim> anims;  // channel 0
    // Lumos surfaces drawn see-through this frame, by actor: their opacity
    // (AActor::SetOpacity), 0..1. See World::update_lumos.
    std::map<Object*, float> lumos_opacity;
    std::map<std::pair<Object*, int>, Anim> channel_anims;  // the other channels
    // How a channel above 0 blends over the ones below (AnimBlendParams): its
    // weight, the bone whose subtree it moves (None: the whole skeleton), and
    // a fade toward a target weight (AnimBlendToAlpha).
    struct ChannelBlend {
        float alpha = 0;
        NameId bone = 0;
        float target = 0, rate = 0;  // weight per second while fading
    };
    std::map<std::pair<Object*, int>, ChannelBlend> channel_blends;
    // Turns scripts give bones on top of their animation (SetBoneRotation):
    // the rotator (Unreal units) and its weight, by actor and bone.
    struct BoneTurn {
        int pitch = 0, yaw = 0, roll = 0;
        float alpha = 0;
    };
    std::map<std::pair<Object*, NameId>, BoneTurn> bone_turns;
    // Where a bone of an actor's skeletal mesh is now, in the world (its
    // animation posed, the mesh placed as it is drawn): origin and X/Y/Z
    // axes. False when the actor has no such bone.
    bool bone_coords(Object* actor, NameId bone, unreal::Vec3& origin, unreal::Vec3 axes[3]);
    // The static mesh actor or volume a collision triangle belongs to (a hit's owner), or nullptr.
    Object* collision_owner(std::uint32_t owner) const {
        return owner > 0 && owner <= collision_owners_.size() ? collision_owners_[owner - 1] : nullptr;
    }

    // Dialogue an actor is saying: the sound's lip-sync curves and how far in
    // it is (PlaySound of a line that carries them; ends with the curves or
    // StopSound).
    struct Speech {
        Object* sound = nullptr;
        std::shared_ptr<const unreal::LipSync> lip;
        float time = 0;
    };
    std::map<Object*, Speech> speech;
    void start_speech(Object* actor, Object* sound);
    std::map<Object*, std::shared_ptr<const unreal::LipSync>> lip_syncs;  // by sound; null: none
    // Starts `sequence` on an actor (play_rate 1 is the sequence's own speed);
    // false when the actor's mesh has no such sequence.
    bool play_anim(Object* actor, NameId sequence, float play_rate, bool loop, int channel = 0, float tween = 0);
    // TweenAnim: blend into the sequence's first frame over `time`, then stop
    // (AnimEnd then, as an animation's end).
    void tween_anim(Object* actor, NameId sequence, float time, int channel = 0);
    // Latent FinishAnim: the actor's state code waits for the channel's
    // animation to end (a looping one finishes its current loop), following
    // whatever the channel plays meanwhile.
    void finish_anim(Object* actor, int channel);
    // AnimIsInGroup: whether the sequence playing on a channel is in a group.
    bool anim_in_group(Object* actor, int channel, NameId group);
    // Animation sets linked to an actor at run time (LinkSkelAnim), searched
    // after its mesh's own; and a sequence's frames and fps from either.
    std::map<Object*, std::vector<Object*>> linked_anims;
    const std::pair<float, float>* find_sequence(Object* actor, NameId sequence);
    const std::map<std::string, std::pair<float, float>>& anim_set_sequences(Object* set);
    // Seconds until a non-looping animation ends (0 when none plays).
    float anim_time_left(Object* actor, int channel = 0) const;
    // How many frames a sequence of a mesh has (0: unknown).
    float sequence_frames(Object* mesh, NameId sequence);
    Anim* anim(Object* actor, int channel);

    // Navigation (navigation.cpp): the level's path network, routes through
    // it, and AI controllers' latent moves and turns.
    // Whether a pawn of this size could walk in a straight line from `start`
    // to within reach of `goal` (an actor's place, with its own size).
    bool walk_reachable(const unreal::Vec3& start, const unreal::Vec3& goal, float radius, float height,
                        float goal_radius = 0, float goal_height = 0) const;
    // A route for a controller's pawn to an actor or a point: fills the
    // controller's RouteCache, RouteGoal and RouteDist and returns the next
    // navigation point to move to (nullptr: no route).
    Object* find_path(Object* controller, Object* goal_actor, const unreal::Vec3* goal_point);
    // Starts a latent MoveTo (no target) or MoveToward on a controller.
    void start_move(Object* controller, Object* target, const unreal::Vec3& destination, float offset);
    struct NavGraph;

    // Animation notifies (KW): an event (AddNotify) or a notify object
    // (AddNotifyObj, Actor.AnimNotifys) fired when an actor's animation passes
    // a frame of a sequence. The engine asks an actor for them once, with the
    // AddAnimNotifys event, before it first animates.
    struct AnimNotifyEntry {
        NameId sequence = 0;
        float frame = -1;   // in the sequence's frames; < 0: use `time`
        float time = 0;     // 0..1 through the sequence
        NameId event = 0;   // AddNotify: the actor's event to call
        Object* object = nullptr;  // AddNotifyObj: the AnimNotify
    };
    std::map<Object*, std::vector<AnimNotifyEntry>> anim_notifies;
    void add_anim_notify(Object* actor, const AnimNotifyEntry& e) { anim_notifies[actor].push_back(e); }
    void add_notify_object(Object* actor, Object* notify);

    // Particle emitters (particles.cpp).
    std::shared_ptr<ParticleSystem> particles;
    // Fluid surfaces: rippling water (fluid.cpp).
    std::shared_ptr<FluidSystem> fluids;

    // A property by name (cached per class); a dummy if the class has none.
    Value& prop(Object* o, std::string_view name);
    // The properties the collision loops read for every actor, by slot (the
    // loops over all actors ask each one for these many times a tick).
    struct CollisionProps {
        enum Which { DeleteMe, CollideActors, BlockActors, Location, Radius, Height, BlockZeroExtent, BlockExtent,
                     DrawType, UseCylinder, BlockPlayers, StaticMesh, DrawScale3D, DrawScale, Rotation, Width, CollideType, Physics };
        Object* o;
        const std::int16_t* slots;
        const Value* v(Which w) const {
            const int s = slots[w];
            return s >= 0 && static_cast<std::size_t>(s) < o->props.size() ? &o->props[static_cast<std::size_t>(s)] : nullptr;
        }
        bool b(Which w) const { const Value* x = v(w); return x && x->as_bool(); }
        float f(Which w) const { const Value* x = v(w); return x ? x->as_float() : 0.0f; }
        int i(Which w) const { const Value* x = v(w); return x ? x->as_int() : 0; }
        Object* obj(Which w) const { const Value* x = v(w); return x ? x->o : nullptr; }
    };
    static CollisionProps collision_props(Object* o) {
        if (!o->cls->collision_slots_set) fill_collision_slots(o->cls);
        return {o, o->cls->collision_slots.data()};
    }
    static void fill_collision_slots(const Class* cls);
    // The actors that collide with actors, in spawn order: the loops that
    // look for what an actor meets need only these, not every actor (a big
    // level has thousands, few of which collide). Scripts cannot switch
    // bCollideActors on (it changes only through SetCollision), so the list
    // is rebuilt when one is spawned, destroyed or switched on, or a game is
    // loaded; it may still hold actors that since stopped colliding, so the
    // loops check each one as before.
    const std::vector<Object*>& colliders();
    // Those of them that may reach into a box on X and Y, as indices into
    // colliders() in its order. Static actors never move (UE2's MoveActor
    // and FarMoveActor refuse them), so they sit in a grid of cells by where
    // they are and how far their shape reaches (touch_reach, which bounds
    // their collision radius too); any other collider is always included.
    // LAPIFORS_GRID_CHECK=1 checks every answer against all colliders.
    std::vector<std::uint32_t> colliders_near(float x0, float y0, float x1, float y1);
    void colliders_changed() { colliders_valid_ = false; }
    Property* find_prop(Class* c, NameId name);

    // Movers (Engine.Mover and subclasses: doors, lifts, moving crates).
    bool is_mover(const Object* o) const;
    // Latent FinishInterpolation: the actor's state code waits until its
    // keyframe move ends.
    void wait_for_interpolation(Object* mover);
    // Actors attached to another's bone (AttachToBone), and placing them.
    std::map<Object*, Object*> bone_attachments;
    void place_bone_attachments();
    // Skeletons (bones.cpp): an actor's bone (None: the root) posed as it is
    // now, in the world, as a matrix (origin and unit axes); its turn
    // relative to its parent bone or in the world; its index (-1: none).
    bool bone_coords(Object* actor, NameId bone, render::Mat4& out);
    bool bone_rotation(Object* actor, NameId bone, bool world_space, std::array<int, 3>& out);
    int bone_index(Object* actor, NameId bone);
    void forget_bone_pose(Object* actor) { bone_poses_.erase(actor); }
    // Whether Lapifors could read any animation sequences for a mesh.
    bool mesh_has_sequences(Object* mesh) { return mesh && !sequences(mesh).empty(); }
    // A mover's bounds where it is now (for the native GetMoverCollision).
    bool mover_bounds(Object* mover, unreal::Vec3& min, unreal::Vec3& max) const;

    // Volumes and zones (volumes.cpp): whether a point is inside a volume's
    // brush, whether an actor's cylinder reaches into one, the PhysicsVolume
    // and zone at a point, and moving an actor's PhysicsVolume, HeadVolume and
    // Region to where it is now, with the engine's events unless `quiet`.
    bool volume_contains(Object* volume, const unreal::Vec3& point);
    bool volume_overlaps(Object* volume, Object* actor);
    bool volume_line(Object* volume, const unreal::Vec3& start, const unreal::Vec3& end, float& time, unreal::Vec3& normal);
    unreal::Vec3 volume_local(Object* volume, const unreal::Vec3& point, bool direction = false);
    Object* physics_volume_at(const unreal::Vec3& point);
    Object* zone_at(const unreal::Vec3& point);
    void update_zone(Object* actor, bool quiet = false);
    // Actor.PlayerCanSeeMe: whether some player's view can see the actor.
    bool player_can_see(Object* actor);
    // The local player's view target (APlayerController::GetViewTarget:
    // ViewTarget, else its Pawn, else the controller), or null.
    Object* local_view_target();
    // AActor::IsOwnedBy: the actor or one of its Owners is `owner`.
    bool owned_by(Object* actor, Object* owner);
    // SetCollision/SetCollisionSize: touch and untouch at once.
    void touch_now(Object* actor);
    bool find_spot(Object* actor, unreal::Vec3& spot);
    bool move_actor(Object* actor, const unreal::Vec3& delta, bool slide);
    // UE2's MoveActor carries the actors based on whatever moves (movers do it
    // in move_mover): each based actor moves by the same delta, and so on
    // down the chain. Bone-attached and bStatic actors stay put.
    void carry_based(Object* base, const unreal::Vec3& delta, int depth = 0);

private:
    bool ticked_ = false;
    Class* player_controller_class_ = nullptr;
    Object* local_player_ = nullptr;  // cache for local_view_target
    Class* controller_class_ = nullptr;
    std::map<std::pair<Class*, NameId>, Property*> prop_cache_;
    // Sequence lengths by mesh object: frames and frames per second.
    std::map<Object*, std::map<std::string, std::pair<float, float>>> sequences_;
    const std::map<std::string, std::pair<float, float>>& sequences(Object* mesh);
    std::map<Object*, std::map<std::string, std::pair<float, float>>> anim_sets_;
    // Each sequence's groups (lower case), by mesh or animation set, then sequence.
    std::map<Object*, std::map<std::string, std::vector<std::string>>> sequence_groups_;
    std::map<Object*, int> finish_anim_waits_;  // actors in FinishAnim, by channel
    const unreal::Package* level_pkg_ = nullptr;
    std::vector<Object*> colliders_;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> collider_cells_;
    std::vector<std::uint32_t> colliders_unplaced_;  // moving ones, volumes, huge ones
    bool colliders_valid_ = false;
    mutable bool polygon_traces_ = false;      // trace_level ignores solid space it starts in (see walk_or_fall)
    std::vector<Object*> collision_owners_;     // static meshes and volumes by triangle owner - 1
    std::vector<char> collision_owner_gone_;   // per owner: no longer blocks (refreshed each tick)
    std::vector<char> collision_owner_volume_;  // per owner: a volume (a BlockingVolume), not a static mesh
    mutable bool skip_volumes_ = false;         // trace_level ignores volumes (a mover that doesn't collide with actors)
    // Who is moving, for which static meshes and volumes block it: 0 a plain
    // trace (anything that blocks), 1 a player's pawn (bBlockPlayers), 2 any
    // other actor (bBlockActors). collision_owner_gone_ bits: 1 gone, 2 lets
    // players through, 4 lets other actors through.
    mutable int mover_kind_ = 0;
    std::vector<Object*> collision_materials_;  // static mesh materials by triangle tag - 1
    void tick_anims(float dt);
    std::set<Object*> notifies_asked_;
    void ask_anim_notifys(Object* actor);
    void fire_anim_notify(Object* actor, const AnimNotifyEntry& e);
    float notify_fraction(Object* actor, const AnimNotifyEntry& e);
    void tick_physics(float dt);
    void update_lumos();
    void update_touching();
    // An actor's touch shape: an upright cylinder, or (CT_Box) a box turned
    // with the actor (half sizes bx, by and h on its own axes; r its XY reach).
    struct TouchShape {
        unreal::Vec3 l{};
        float r = 0, h = 0;
        bool box = false;
        float bx = 0, by = 0;
        unreal::Vec3 ax{}, ay{}, az{};
    };
    TouchShape touch_shape(Object* o);
    static bool touch_shapes_overlap(const TouchShape& m, const TouchShape& o);
    // A distance from the actor's location beyond which its touch shape
    // reaches nothing: two shapes further apart than the sum of theirs
    // cannot overlap (touch_shapes_overlap), so most pairs need no shape.
    static float touch_reach(const CollisionProps& c);
    void apply_touching(std::set<std::pair<Object*, Object*>> now);
    struct Guard {
        bool& flag;
        explicit Guard(bool& f) : flag(f) { flag = true; }
        ~Guard() { flag = false; }
    };
    bool in_touching_ = false;
    bool controlled_by_player(Object* pawn);
    void modify_velocity(Object* a, float dt, const unreal::Vec3& old_vel, unreal::Vec3& loc, unreal::Vec3& vel);
    bool phys_logged(Object* a);
    std::size_t next_actor_number_ = 0;  // spawned actors' names: Class + number
    bool collides_as_cylinder(Object* o);
    std::set<std::pair<Object*, Object*>> touching_;
    std::map<Object*, unreal::Vec3> last_location_;
    bool touching_primed_ = false;  // update_touching has run once in this level  // for touch tests: who moved
    std::set<std::pair<Object*, Object*>> bumped_;  // pairs in blocking contact
    // Movers (see mover.cpp): their collision in their own space, the ones in
    // the level, pawns walking into one this tick and last tick, and the
    // movers whose state code waits in FinishInterpolation.
    struct MoverShape;
    struct MoverPose;
    mutable std::unordered_map<const Object*, std::shared_ptr<MoverShape>> mover_shapes_;
    std::vector<Object*> movers_;
    mutable Class* mover_class_ = nullptr;
    std::set<std::pair<Object*, Object*>> mover_contacts_, mover_contacts_now_;
    std::set<Object*> waiting_interpolation_;
    const MoverShape* mover_shape(const Object* m) const;
    MoverPose mover_pose(const Object* m) const;
    bool encroaches(const MoverShape& shape, const MoverPose& pose, Object* other) const;
    bool encroaches_at(const MoverShape& shape, const MoverPose& pose, const unreal::Vec3& centre, float radius, float height) const;
    bool walk_into_mover(Object* walker, const unreal::Vec3& from, const unreal::Vec3& to) const;
    bool move_mover(Object* m, const unreal::Vec3& location, const Value& rotation);
    void tick_movers(float dt);
    void note_mover_contact(Object* pawn, Object* mover) { mover_contacts_now_.insert({pawn, mover}); }
    // Engine notifications that a pawn's controller sees first, as Unreal
    // sends them: NotifyBump, NotifyLanded, NotifyHitWall; when the
    // controller returns true the pawn's own event is not sent.
    Object* pawn_controller(Object* actor);
    void notify_bump(Object* actor, Object* other);
    void notify_landed(Object* actor, const Value& normal);
    void notify_hit_wall(Object* actor, const Value& normal, Object* wall);
    bool try_mount(Object* pawn, const unreal::Vec3& wall_normal, Object* wall);
    void set_floor_base(Object* pawn, Object* floor_actor);
    void walk_or_fall(Object* a, float dt);
    void check_kill_z(Object* a, float old_z);
    // traces.cpp: the simple physics modes.
    static constexpr int kPhysFlying = 4, kPhysSwimming = 3, kPhysRotating = 5, kPhysProjectile = 6, kPhysInterpolating = 7, kPhysMovingBrush = 8, kPhysTrailer = 10;
    void move_projectile(Object* a, float dt);
    void physics_rotation(Object* a, float dt);
    void fly_or_swim(Object* a, float dt);
    int pawn_rotation(Object* pawn, std::array<int, 3> desired, float dt, int default_yaw_rate);
    void trail_owner(Object* a);
    void follow_spline(Object* manager, float dt);
    // Navigation (navigation.cpp)
    struct Move {
        Object* target = nullptr;  // MoveToward's goal (nullptr: MoveTo a point)
        unreal::Vec3 destination{};
        float offset = 0, timer = 0, best = 1e30f, stuck = 0;
    };
    std::map<Object*, Move> moves_;               // by controller
    std::map<Object*, bool> moving_anim_;         // pawns playing a movement animation
    std::map<Object*, float> landing_wait_;       // WaitForLanding: seconds waited
    float sight_timer_ = 0;                        // seconds to the next SeePlayer check
    void check_sight();
    std::shared_ptr<NavGraph> nav_;
    const NavGraph& nav();
    void tick_ai(float dt);
    void tick_move(Object* controller, Object* pawn, Move& m, float dt);
    void turn_pawn(Object* controller, Object* pawn, float dt);
    void turn_player_pawn(Object* controller, Object* pawn, float dt);
    void update_movement_anim(Object* pawn);
    void forget_navigation(Object* a);
    bool ai_moving(Object* pawn) const;  // an AI MoveTo/MoveToward steers it
    void build_mesh_collision(const unreal::Package& pkg, const std::vector<unreal::ObjectRef>& refs);
    struct BonePose;
    std::map<Object*, std::shared_ptr<const scene::ActorModel>> skeletons_;  // by mesh; null: not skeletal
    std::map<Object*, std::shared_ptr<BonePose>> bone_poses_;              // by actor
    const BonePose* bone_pose(Object* actor);
    struct VolumeShape;
    // Where a volume's brush sits (volumes.cpp): its world bounds `lo`/`hi`.
    struct VolumePlace {
        unreal::Vec3 loc{}, post{1, 1, 1}, main{1, 1, 1}, pivot{};
        bool turned = false;
        bool fixed = false;  // bStatic: placed once
        render::Mat4 rot;
        unreal::Vec3 lo{}, hi{};
    };
    std::map<Object*, std::shared_ptr<VolumePlace>> volume_places_;
    const VolumePlace& volume_place(Object* volume);
    static unreal::Vec3 place_local(const VolumePlace& place, const unreal::Vec3& point, bool direction = false);
    bool shape_contains(const VolumeShape& shape, const VolumePlace& place, const unreal::Vec3& point);
    std::map<const Object*, std::shared_ptr<VolumeShape>> volume_shapes_;  // by brush model
    std::unordered_map<const Object*, const VolumeShape*> volume_shape_by_brush_;
    const VolumeShape* load_volume_shape(Object* brush);
    std::vector<Object*> physics_volumes_;
    // Per physics volume (same order): its world box, and whether it can move.
    struct PhysicsVolumeBox { const VolumePlace* place; bool fixed; };
    std::vector<PhysicsVolumeBox> physics_volume_boxes_;
    void place_physics_volumes(bool moved_only = false);
    // The actors that can move, each with where its zone was last found
    // (rebuilt when actors come or go).
    struct ZoneWatch { Object* actor; std::size_t location_slot; unreal::Vec3 last; };
    std::vector<ZoneWatch> zone_watch_;
    bool zone_watch_stale_ = true;
    Object* default_volume_ = nullptr;  // the level's DefaultPhysicsVolume
    Class* volume_class_ = nullptr;
    Class* physics_volume_class_ = nullptr;
    Class* pawn_class_ = nullptr;
    Class* pawn_class() {
        if (!pawn_class_) pawn_class_ = rt.find_class("Engine", "Pawn");
        return pawn_class_;
    }
    const VolumeShape* volume_shape(Object* volume);
    void start_zones();
    void note_spawned_volume(Object* actor);
    void update_zones();
    void begin_play(Object* a);
    void assign_location(Object* a, const Value& v);
};

// Registers the Engine natives that need a World (Actor, Controller, Pawn, ...).
void register_engine_natives(Runtime& rt);
// The Controller and Pawn natives for paths and AI movement (navigation.cpp).
void register_navigation_natives(Runtime& rt);
// GetBoneCoords, GetBoneRotation, HasBone, GetRootLocation/Rotation (bones.cpp).
void register_bone_natives(Runtime& rt);
// A matrix's turn as a rotator (pitch, yaw, roll).
std::array<int, 3> rotator_of(const render::Mat4& m);
// Volume.Encompasses (volumes.cpp).
void register_volume_natives(Runtime& rt);

}  // namespace lapifors::vm
