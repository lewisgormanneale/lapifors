#pragma once

#include <algorithm>

// The UnrealScript runtime: classes linked from script packages, objects with
// their property values, and the interpreter that runs compiled bytecode.

#include <cstdint>
#include <filesystem>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "unreal/ini.h"
#include "unreal/package_set.h"
#include "unreal/script.h"
#include "vm/names.h"
#include "vm/value.h"

namespace lapifors::vm {

struct Class;
struct Function;
// UE2 state flag for the class's default (auto) state.
inline constexpr std::uint32_t kStateAuto = 0x2;

struct State;
struct ScriptStructType;
struct Enum;

enum class PropKind : std::uint8_t {
    Byte, Int, Bool, Float, Object, Class, Name, String, Struct, Array, Delegate, Map, FixedArray, Pointer
};

// Property flags (CPF_*) that the VM uses.
constexpr std::uint32_t kParm = 0x80, kOutParm = 0x100, kReturnParm = 0x400, kOptionalParm = 0x10,
                        kCoerceParm = 0x800, kSkipParm = 0x200, kConfig = 0x4000, kLocalized = 0x8000,
                        kInput = 0x4;
// Function flags (FUNC_*).
constexpr std::uint32_t kFuncFinal = 0x1, kFuncIterator = 0x4, kFuncLatent = 0x8, kFuncSingular = 0x20,
                        kFuncExec = 0x200, kFuncNative = 0x400, kFuncEvent = 0x800, kFuncOperator = 0x1000, kFuncStatic = 0x2000,
                        kFuncDelegate = 0x100000;

struct Property {
    NameId name = 0;
    PropKind kind = PropKind::Int;
    std::uint32_t flags = 0;
    int array_dim = 1;
    int slot = 0;                       // first slot in the owner's storage
    ScriptStructType* struct_type = nullptr;  // Struct
    Enum* enum_type = nullptr;          // Byte
    std::unique_ptr<Property> inner;    // Array: element type
    Value default_value() const;        // zero value of this type
};

// Anything that holds properties in slots: structs, functions (params and locals), classes.
struct Struct {
    NameId name = 0;
    std::string path;                   // Package.Outer.Name, for messages
    Struct* super = nullptr;
    std::vector<Property*> properties;  // own and inherited, by slot order
    std::vector<std::unique_ptr<Property>> own_properties;
    int num_slots = 0;
    // Bytecode
    std::vector<unreal::Expr> code;
    std::unordered_map<std::uint32_t, std::size_t> statement_at;  // memory offset -> index in code
    const unreal::Package* package = nullptr;  // where the bytecode's references point
    virtual ~Struct() = default;
    Property* find_property(NameId n) const;
};

struct ScriptStructType : Struct {};

struct Enum {
    NameId name = 0;
    std::vector<NameId> values;
};

struct Function : Struct {
    std::uint32_t function_flags = 0;
    int native_index = 0;
    std::uint8_t operator_precedence = 0;
    std::string friendly_name;      // operators: the symbol ("+", "==")
    std::vector<Property*> params;  // in order, excluding the return value
    Property* return_value = nullptr;
    Class* owner = nullptr;         // the class (or state's class) it was declared in
    State* state = nullptr;         // set for functions declared inside a state
    bool is(std::uint32_t f) const { return (function_flags & f) != 0; }
};

struct State : Struct {
    std::unordered_map<NameId, Function*> functions;  // own functions only
    std::uint64_t ignore_mask = 0;
    std::uint32_t state_flags = 0;  // UE2: 0x1 editable, 0x2 auto, 0x4 simulated
    std::uint16_t label_table_offset = 0xFFFF;
    Class* owner = nullptr;
    std::vector<NameId> ignores;  // names of ignored functions
};

struct Object;

struct Class : State {
    std::uint32_t class_flags = 0;
    Class* super_class = nullptr;
    Class* within = nullptr;
    NameId config_name = 0;
    NameId package_name = 0;
    std::unordered_map<NameId, State*> states;         // own states
    Object* defaults = nullptr;
    Object* class_object = nullptr;  // the object scripts see for this class
    // Slots of the properties the world's collision loops read for every
    // actor (World::collision_props); filled on first use, -1 where absent.
    mutable std::array<std::int16_t, 21> collision_slots{};
    mutable bool collision_slots_set = false;
    bool is_a(const Class* other) const;
    // Lookups through the super class chain.
    Function* find_function(NameId n) const;
    State* find_state(NameId n) const;
    State* auto_state() const;
};

struct Object {
    Class* cls = nullptr;
    std::uint64_t serial = 0;  // creation order (ObjectOrder)
    NameId name = 0;
    Object* outer = nullptr;
    std::vector<Value> props;  // cls->num_slots values
    State* state = nullptr;    // current state, or nullptr
    std::uint32_t flags = 0;
    // For objects created from a package export that is not script (textures, sounds...).
    unreal::ObjectHandle source;
    Class* as_class = nullptr;  // set when this object stands for a class
    std::shared_ptr<struct Frame> state_frame;  // running state code, if any
    double sleep_until = 0;                     // latent Sleep: state code waits until then
    int latent_action = 0;  // a latent native the state code waits on (its native index: 502 MoveToward...), 0: none
    // GotoState bookkeeping, as Unreal's RF_InEndState/RF_StateChanged: a
    // GotoState inside EndState or BeginState wins over the one that ran it.
    bool in_end_state = false;
    std::uint32_t state_serial = 0;
    // Engine events (probes such as Tick, Touch, SeePlayer) switched off by
    // Disable; a state change switches them back on, as in Unreal.
    std::vector<NameId> disabled_probes;
    bool probing(NameId event) const {
        return disabled_probes.empty() || std::find(disabled_probes.begin(), disabled_probes.end(), event) == disabled_probes.end();
    }
    bool is_a(const Class* c) const { return cls && cls->is_a(c); }
};

// Objects in the order they were created (None first). Containers keyed by
// objects use it, so what the engine does in their order (Touch and UnTouch
// events, animation notifies, moves...) happens in the same order on every
// run: ordered by address, it changed from run to run with where the memory
// allocator put each block of objects.
struct ObjectOrder {
    static std::uint64_t key(const Object* o) { return o ? o->serial + 1 : 0; }
    bool operator()(const Object* a, const Object* b) const { return key(a) < key(b); }
    template <class O, class T>
        requires std::is_convertible_v<O, const Object*>
    bool operator()(const std::pair<O, T>& a, const std::pair<O, T>& b) const {
        if (key(a.first) != key(b.first)) return key(a.first) < key(b.first);
        if constexpr (std::is_convertible_v<T, const Object*>) return key(a.second) < key(b.second);
        else return a.second < b.second;
    }
};
template <class V, class K = Object*>
using ObjectMap = std::map<K, V, ObjectOrder>;
template <class K = Object*>
using ObjectSet = std::set<K, ObjectOrder>;
// An unordered pair of objects, the one created first first.
using ObjectPair = std::pair<Object*, Object*>;
using ObjectPairSet = ObjectSet<ObjectPair>;
inline ObjectPair object_pair(Object* a, Object* b) { return ObjectOrder::key(a) < ObjectOrder::key(b) ? ObjectPair{a, b} : ObjectPair{b, a}; }

class Runtime;

// A call frame: the function being run, its locals, the object it runs on.
struct Frame {
    explicit Frame(Runtime& r) : rt(r) {}
    Runtime& rt;
    Object* self = nullptr;
    Struct* node = nullptr;       // function or state whose code runs
    std::vector<Value> locals;
    std::size_t pc = 0;           // next statement index
    Value switch_value;
    struct Iteration {
        std::vector<std::vector<Value>> items;
        std::size_t next = 0;
        std::vector<Value*> outs;   // where each step's values go
        std::size_t body = 0;       // first statement of the loop body
        std::int32_t end = 0;       // memory offset of the closing IteratorPop
    };
    std::vector<Iteration> iterations;
    Value result;                 // set by return
    bool has_result = false;
    std::uint64_t omitted = 0;    // bit i set: optional parameter i was not passed
    bool state_code = false;      // running a state's code (can be suspended by latent calls)
    Frame* caller = nullptr;
};

using NativeFn = std::function<void(Frame& caller, Object* self, std::vector<Value*>& args, Value& result)>;
// A foreach iterator: returns, for each step, the values of its out parameters
// (in parameter order; other parameters keep their slot empty).
using IteratorFn = std::function<std::vector<std::vector<Value>>(Frame& caller, Object* self, std::vector<Value*>& args)>;

struct RuntimeStats {
    std::size_t classes = 0, functions = 0, states = 0, structs = 0, objects = 0;
};

// Actor.PlaySound's arguments, with the actor's defaults filled in for those
// the script left out (TransientSoundVolume, TransientSoundRadius, ...).
struct SoundRequest {
    Object* actor = nullptr;
    Object* sound = nullptr;
    int slot = 1;           // ESoundSlot: 0 (SLOT_None) never replaces a sound
    float volume = 1;       // 0..1
    bool no_override = false;  // leave a sound already playing in the slot alone
    float radius = 300;     // full volume within it; fades out to 100 times it
    float pitch = 1;
    bool attenuate = true;  // false: no fall-off with distance
    bool no3d = false;      // KW: plays in the middle, at full volume
};

class Runtime {
public:
    // `system` is the folder with the script packages (Core.u, Engine.u, ...);
    // other packages are found under its parent (the game data folder).
    explicit Runtime(std::filesystem::path system);
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // Finds and links a class by name ("Engine.Actor" or just "Actor" once loaded).
    Class* find_class(std::string_view package, std::string_view name);
    Class* find_class(std::string_view qualified);

    // A class that exists only inside the engine (Core.Class, Engine.Viewport...).
    Class* intrinsic_class(std::string_view name);

    // Creates an object of `cls` with its defaults.
    Object* new_object(Class* cls, Object* outer = nullptr, NameId name = 0);

    // Calls `fn` on `self` with the given argument values; returns the result.
    Value call(Object* self, Function* fn, std::vector<Value> args);
    // Calls a function by name (virtual: the object's state and class decide).
    Value call(Object* self, std::string_view function, std::vector<Value> args);
    // Like call, and copies out parameters back into `args`.
    Value call_out(Object* self, std::string_view function, std::vector<Value>& args);
    Function* find_function(Object* self, NameId name, bool global_only = false) const;
    // Switches an object's state (0 leaves all states), calling EndState and BeginState.
    void goto_state(Object* self, NameId state, NameId label = 0);

    void register_native(std::string_view class_name, std::string_view function, NativeFn fn);
    // Runs `fn` in place of a script (non-native) function, for the few places
    // Lapifors deliberately differs from the game's scripts (such as offering
    // more screen sizes than the game's fixed list).
    void register_script_override(std::string_view class_name, std::string_view function, NativeFn fn);
    const NativeFn* script_override(const Function& fn) const;
    // Lapifors additions around a script function that still runs: `before`
    // runs first and returns true when it has done the call itself (the
    // script is skipped; used for controls Lapifors adds to the game's
    // menus); `after` runs once the script has returned.
    using BeforeFn = std::function<bool(Frame& caller, Object* self, std::vector<Value*>& args, Value& result)>;
    struct ScriptHooks {
        BeforeFn before;
        NativeFn after;
    };
    void register_script_before(std::string_view class_name, std::string_view function, BeforeFn fn);
    void register_script_after(std::string_view class_name, std::string_view function, NativeFn fn);
    const ScriptHooks* script_hooks(const Function& fn) const;
    void register_iterator(std::string_view class_name, std::string_view function, IteratorFn fn);
    const IteratorFn* iterator(const Function& fn) const;

    // Runs an object's state code until it finishes or waits on a latent function.
    void run_state_code(Object* self);

    // Configuration: the game's settings (Default.ini) and the player's (defuser.ini),
    // read from the system folder; config properties take their values from them
    // as classes link. "System" or "User" picks one.
    unreal::IniFile& config(std::string_view which = "System");
    // The game's System folder (the scripts name files relative to it).
    const std::filesystem::path& system_dir() const;
    // A setting the player changed (options menu, key bindings): set in the
    // config and kept in Lapifors<System|User>.ini in the game data folder
    // (beside the Save folder), which is read over the game's own next run.
    void set_setting(std::string_view which, std::string_view section, std::string_view key, std::string value);
    // A setting the player changed in Lapifors (not the game's default).
    std::optional<std::string> player_setting(std::string_view which, std::string_view section, std::string_view key) const;
    // Localized text from <package>.int (the current language's file).
    std::string localize(std::string_view section, std::string_view key, std::string_view package);
    // If set, sees every localized string before the game does (Lapifors'
    // controller button names in the game's hints).
    std::function<void(std::string& text)> localize_filter;
    std::string language = "int";
    // Sets a property from its text form, as in an ini file ("(X=1,Y=2)", "True", "HGame.Harry").
    bool import_text(const Property& p, std::string_view text, Value& out);

    double time = 0;  // game time in seconds, for latent functions
    struct World* world = nullptr;  // the level being played, for Engine natives
    // Sound objects the game plays (set by the engine that owns the audio):
    // Actor.PlaySound with its arguments resolved (see SoundRequest), stopping
    // an actor's sounds (one sound, or all of them for null), and how long a
    // sound lasts in seconds (0: unknown).
    std::function<void(const struct SoundRequest&)> play_sound;
    std::function<void(Object* actor, Object* sound)> stop_sound;
    std::function<float(Object* sound)> sound_duration;
    // Music (the game's Music folder, by song name): start one, giving a
    // handle (0: none), and stop one or all, each fading over seconds.
    std::function<int(const std::string& song, float fade_in, bool loop, bool stab)> play_music;
    std::function<void(int handle, float fade_out)> stop_music;
    std::function<void(float fade_out)> stop_all_music;
    std::string level_package;      // its map package's name, for actors' path names
    // An object as string(Object) gives it: its path, "Package.Name" (a
    // class: "Package.Class"; an actor: "MapName.ActorName").
    std::string path_name(const Object* o) const;
    class CanvasSystem* canvas = nullptr;  // 2D drawing, for Canvas natives
    class GuiSystem* gui = nullptr;        // the menu system, for GUI natives
    // Console commands from scripts ("get ini:...", "open map"...); returns the reply.
    std::function<std::string(std::string_view)> console_command;
    // A command the player typed (the console's Interaction.ConsoleCommand):
    // the player's exec functions first, then the engine's commands.
    std::function<void(std::string_view)> player_command;

    // Saved games: the folder they go in (<game data>/Save) and a slot's file.
    std::filesystem::path save_dir;
    std::filesystem::path save_file(int slot) const { return save_dir / ("Save" + std::to_string(slot) + ".lapsave"); }
    // Drops the objects made from a package's exports, so the next lookup
    // makes them afresh from the package (a level entered again starts anew).
    void forget_package_objects(const unreal::Package& pkg);
    // Makes an object without instancing its class's subobjects (restoring a save).
    Object* new_bare_object(Class* cls, Object* outer, NameId name);
    // Calls `fn` for every object made so far whose class is `cls` or a subclass.
    void for_each_object(const Class* cls, const std::function<void(Object*)>& fn);

    // Messages from the scripts (Log, Warn) and from the VM itself.
    std::function<void(const std::string&)> log;

    RuntimeStats stats() const;
    // Natives the scripts called that are not implemented yet, with call counts.
    void note_missing_native(const Function& fn);
    std::vector<std::pair<std::string, std::size_t>> missing_natives() const;
    std::string describe(const Value& v) const;
    std::unordered_set<NameId> trace;  // function names to log when called (debugging)

    // Internal, used by the interpreter and natives.
    unreal::PackageSet& packages() { return packages_; }
    Struct* field(const unreal::Package& pkg, unreal::ObjectRef ref);  // links on demand
    Object* object_for(const unreal::Package& pkg, unreal::ObjectRef ref);  // for object constants
    Property* property(const unreal::Package& pkg, unreal::ObjectRef ref);   // variables in bytecode
    Function* native_function(int index) const;                              // by native index
    const Enum* enum_for(const Object* o) const;                              // an enum's object
    // Loads "Package.[Group.]Name" (a class when `cls` is Core.Class).
    Object* load_object(std::string_view path, Class* cls);
    void run(Frame& frame);
    const NativeFn* native(const Function& fn) const;
    Value& property_ref(Object* obj, const Property& p, int index = 0);
    // A property by name, for natives (cached per class); a scratch value if the
    // object's class has no such property.
    Value& prop(Object* o, std::string_view name);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    unreal::PackageSet packages_;
};

}  // namespace lapifors::vm
