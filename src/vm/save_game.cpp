// Saved games. The original engine saved a game by writing the level package
// as it was (every actor and object with its properties) to Save/SaveN.usa
// and loaded one by opening that package as the level. Lapifors does the same
// with its own file: a snapshot of the level's objects (actors, and every
// object they refer to that the level made or owns), their states and running
// state code, and the animations playing, deflate-compressed. Objects from
// other packages (textures, sounds, classes) are written as references.
//
// File: "LAPSAVE\0", u32 version, u64 size of the data, then the data
// compressed with deflate (miniz).

#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include <miniz.h>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/model.h"
#include "unreal/package.h"
#include "vm/world.h"

namespace lapifors::vm {

namespace {

// The property a save names: "Name" is the first of that name in the class's
// properties (super classes first), "Name#N" the Nth (a shadowing redeclaration).
Property* saved_property(const Class& cls, const std::string& saved) {
    std::string name = saved;
    int nth = 1;
    if (const auto hash = saved.rfind('#'); hash != std::string::npos) {
        name = saved.substr(0, hash);
        nth = std::atoi(saved.c_str() + hash + 1);
    }
    const NameId id = intern(name);
    for (Property* p : cls.properties)
        if (p->name == id && --nth == 0) return p;
    return nullptr;
}

constexpr char kMagic[8] = {'L', 'A', 'P', 'S', 'A', 'V', 'E', '\0'};
constexpr std::uint32_t kVersion = 2;
// Latent actions a restored controller can take up again (see navigation.cpp).
constexpr int kLatentMoveTo = 500, kLatentMoveToward = 502;
constexpr double kForever = 1e299;  // sleep_until at or past this waits on something else

enum class Kind : std::uint8_t { Export = 0, Made = 1, Class = 2, Defaults = 3, Engine = 4 };

// The background writer: one thread, jobs in order.
class SaveFileQueue {
public:
    ~SaveFileQueue() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();  // a save under way at exit still reaches the disk
    }
    void push(std::function<void()> job) {
        std::lock_guard lock(mutex_);
        if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
        jobs_.push_back(std::move(job));
        ++outstanding_;
        wake_.notify_all();
    }
    std::vector<std::string> settle() {
        std::unique_lock lock(mutex_);
        done_.wait(lock, [this] { return outstanding_ == 0; });
        return std::exchange(errors_, {});
    }
    void error(std::string e) {
        std::lock_guard lock(mutex_);
        errors_.push_back(std::move(e));
    }

private:
    void run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (jobs_.empty()) return;  // stopping, nothing left
            auto job = std::move(jobs_.front());
            jobs_.pop_front();
            lock.unlock();
            job();
            lock.lock();
            if (--outstanding_ == 0) done_.notify_all();
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<std::function<void()>> jobs_;
    std::size_t outstanding_ = 0;
    std::vector<std::string> errors_;
    bool stopping_ = false;
    std::thread worker_;
};

SaveFileQueue& save_queue() {
    static SaveFileQueue queue;
    return queue;
}

struct Writer {
    std::string out;
    void u8(std::uint8_t v) { out.push_back(static_cast<char>(v)); }
    void u32(std::uint32_t v) { for (int i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>(v >> (8 * i))); }
    void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
    void u64(std::uint64_t v) { for (int i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(v >> (8 * i))); }
    void f32(float v) {
        std::uint32_t b;
        std::memcpy(&b, &v, 4);
        u32(b);
    }
    void f64(double v) {
        std::uint64_t b;
        std::memcpy(&b, &v, 8);
        u64(b);
    }
    void str(std::string_view s) {
        u32(static_cast<std::uint32_t>(s.size()));
        out.append(s);
    }
};

struct Reader {
    const std::string& in;
    std::size_t pos = 0;
    bool bad = false;
    bool need(std::size_t n) {
        if (pos + n > in.size()) bad = true;
        return !bad;
    }
    std::uint8_t u8() { return need(1) ? static_cast<std::uint8_t>(in[pos++]) : 0; }
    std::uint32_t u32() {
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(u8()) << (8 * i);
        return v;
    }
    std::int32_t i32() { return static_cast<std::int32_t>(u32()); }
    std::uint64_t u64() {
        std::uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(u8()) << (8 * i);
        return v;
    }
    float f32() {
        const std::uint32_t b = u32();
        float v;
        std::memcpy(&v, &b, 4);
        return v;
    }
    double f64() {
        const std::uint64_t b = u64();
        double v;
        std::memcpy(&v, &b, 8);
        return v;
    }
    std::string str() {
        const std::uint32_t n = u32();
        if (!need(n)) return {};
        std::string s = in.substr(pos, n);
        pos += n;
        return s;
    }
    // A count of things still to read, each at least `min_size` bytes.
    std::uint32_t count(std::size_t min_size = 1) {
        const std::uint32_t n = u32();
        if (static_cast<std::uint64_t>(n) * min_size > in.size() - std::min(pos, in.size())) bad = true;
        return bad ? 0 : n;
    }
};

// The objects a save refers to, numbered; `full` ones have their values written.
struct ObjectTable {
    Runtime& rt;
    const unreal::Package* level_package;
    const std::map<Object*, std::string>& engine_objects;
    std::vector<Object*> objects;
    std::unordered_map<Object*, std::int32_t> index;
    std::vector<Object*> pending;  // full objects whose values are not walked yet

    Kind kind_of(Object* o) const {
        if (engine_objects.count(o)) return Kind::Engine;
        if (o->as_class) return Kind::Class;
        if (o->cls && o->cls->defaults == o) return Kind::Defaults;
        if (o->source) return Kind::Export;
        return Kind::Made;
    }
    bool full(Object* o) const {
        const Kind k = kind_of(o);
        return k == Kind::Made || (k == Kind::Export && o->source.pkg == level_package);
    }
    std::int32_t ref(Object* o) {
        if (!o) return -1;
        if (auto it = index.find(o); it != index.end()) return it->second;
        // Objects with no class that stand for nothing (engine stand-ins) are None.
        if (!o->cls && !o->as_class && !engine_objects.count(o)) return -1;
        const auto i = static_cast<std::int32_t>(objects.size());
        objects.push_back(o);
        index[o] = i;
        if (full(o)) pending.push_back(o);
        if (o->outer) ref(o->outer);
        return i;
    }
    void walk(const Value& v) {
        if (v.type == ValueType::Object || v.type == ValueType::Delegate) ref(v.o);
        for (const Value& e : v.elems) walk(e);
    }
    void walk_all() {
        while (!pending.empty()) {
            Object* o = pending.back();
            pending.pop_back();
            for (const Value& v : o->props) walk(v);
        }
    }
};

void write_value(Writer& w, ObjectTable& t, const Value& v) {
    w.u8(static_cast<std::uint8_t>(v.type));
    switch (v.type) {
        case ValueType::None: break;
        case ValueType::Byte: case ValueType::Int: case ValueType::Bool: w.i32(v.i); break;
        case ValueType::Float: w.f32(v.f); break;
        case ValueType::Name: w.str(v.i ? name_text(v.i) : std::string()); break;
        case ValueType::String: w.str(v.s); break;
        case ValueType::Object: w.i32(t.ref(v.o)); break;
        case ValueType::Delegate:
            w.str(v.i ? name_text(v.i) : std::string());
            w.i32(t.ref(v.o));
            break;
        case ValueType::Struct: case ValueType::Array:
            w.u32(static_cast<std::uint32_t>(v.elems.size()));
            for (const Value& e : v.elems) write_value(w, t, e);
            break;
    }
}

Value read_value(Reader& r, const std::vector<Object*>& objects, int depth = 0) {
    Value v;
    const auto type = r.u8();
    if (type > static_cast<std::uint8_t>(ValueType::Delegate) || depth > 64) {
        r.bad = true;
        return v;
    }
    v.type = static_cast<ValueType>(type);
    auto object = [&](std::int32_t i) -> Object* {
        if (i < 0) return nullptr;
        if (static_cast<std::size_t>(i) >= objects.size()) {
            r.bad = true;
            return nullptr;
        }
        return objects[static_cast<std::size_t>(i)];
    };
    switch (v.type) {
        case ValueType::None: break;
        case ValueType::Byte: case ValueType::Int: case ValueType::Bool: v.i = r.i32(); break;
        case ValueType::Float: v.f = r.f32(); break;
        case ValueType::Name: {
            const std::string n = r.str();
            v.i = n.empty() ? 0 : intern(n);
            break;
        }
        case ValueType::String: v.s = r.str(); break;
        case ValueType::Object: v.o = object(r.i32()); break;
        case ValueType::Delegate: {
            const std::string n = r.str();
            v.i = n.empty() ? 0 : intern(n);
            v.o = object(r.i32());
            break;
        }
        case ValueType::Struct: case ValueType::Array: {
            const std::uint32_t n = r.count();
            v.elems.reserve(n);
            for (std::uint32_t k = 0; k < n && !r.bad; ++k) v.elems.push_back(read_value(r, objects, depth + 1));
            break;
        }
    }
    return v;
}

// A state's or class's code by its path ("Package.Class.State" or "Package.Class").
Struct* find_code(Runtime& rt, const std::string& path) {
    if (Class* c = rt.find_class(path)) return c;
    const auto dot = path.rfind('.');
    if (dot == std::string::npos) return nullptr;
    Class* c = rt.find_class(path.substr(0, dot));
    if (!c) return nullptr;
    auto it = c->states.find(intern(path.substr(dot + 1)));
    return it == c->states.end() ? nullptr : it->second;
}

}  // namespace

bool World::save_game(const std::filesystem::path& file, const std::map<Object*, std::string>& engine_objects,
                      [[maybe_unused]] std::string& error) {  // write errors come from save_files_settled()
    const unreal::Package* pkg = rt.packages().get(map_name);
    ObjectTable t{rt, pkg, engine_objects, {}, {}, {}};
    for (Object* a : actors) t.ref(a);
    for (Object* o : {level, game, world_info}) t.ref(o);
    for (const auto& [a, entries] : anim_notifies)
        if (t.index.count(a))
            for (const auto& e : entries) t.ref(e.object);
    t.walk_all();
    // State code and animations can refer to objects too (only through the
    // actors above, which are in the table already).
    Writer body;
    body.str(map_name);
    body.f64(rt.time);
    body.u8(ticked_ ? 1 : 0);
    body.u32(static_cast<std::uint32_t>(t.objects.size()));
    for (Object* o : t.objects) {
        const Kind k = t.kind_of(o);
        body.u8(static_cast<std::uint8_t>(k));
        switch (k) {
            case Kind::Export:
                body.str(o->source.pkg->name_of_package());
                body.i32(o->source.ref);
                break;
            case Kind::Made:
                body.str(o->cls->path);
                body.str(name_text(o->name));
                body.i32(t.index.count(o->outer) ? t.index[o->outer] : -1);
                break;
            case Kind::Class: body.str(o->as_class->path); break;
            case Kind::Defaults: body.str(o->cls->path); break;
            case Kind::Engine: body.str(engine_objects.at(o)); break;
        }
    }
    // The values of the level's own objects, by property name.
    std::vector<Object*> full;
    for (Object* o : t.objects)
        if (t.full(o)) full.push_back(o);
    body.u32(static_cast<std::uint32_t>(full.size()));
    for (Object* o : full) {
        body.i32(t.index[o]);
        body.u32(o->flags);
        body.str(o->state ? name_text(o->state->name) : std::string());
        const Frame* f = o->state_frame.get();
        const bool code = f && f->node && f->iterations.empty();
        body.u8(code ? 1 : 0);
        if (code) {
            body.str(f->node->path);
            body.u32(static_cast<std::uint32_t>(f->pc));
            body.f64(o->sleep_until >= kForever ? o->sleep_until : std::max(0.0, o->sleep_until - rt.time));
            body.i32(o->latent_action);
        }
        std::uint32_t count = 0;
        for (const Property* p : o->cls->properties) count += static_cast<std::uint32_t>(p->array_dim);
        body.u32(count);
        // A class may declare a property its super class already has (BaseCam's
        // bDoWorldCollisionCheck shadows KWPawn's): each is its own variable, so
        // the second of a name is saved as "Name#2", the third "Name#3".
        std::map<NameId, int> seen;
        for (const Property* p : o->cls->properties) {
            const int nth = ++seen[p->name];
            const std::string saved = nth == 1 ? std::string(name_text(p->name)) : std::string(name_text(p->name)) + "#" + std::to_string(nth);
            for (int i = 0; i < p->array_dim; ++i) {
                body.str(saved);
                body.i32(i);
                const std::size_t slot = static_cast<std::size_t>(p->slot + i);
                write_value(body, t, slot < o->props.size() ? o->props[slot] : Value{});
            }
        }
    }
    t.walk_all();  // write_value only refers to objects already in the table
    // The level: its actors in order, its special actors, animations, contacts.
    body.u32(static_cast<std::uint32_t>(actors.size()));
    for (Object* a : actors) body.i32(t.index[a]);
    for (Object* o : {level, game, world_info}) body.i32(o && t.index.count(o) ? t.index[o] : -1);
    std::vector<std::tuple<Object*, int, const Anim*>> all_anims;
    for (const auto& [a, an] : anims) all_anims.emplace_back(a, 0, &an);
    for (const auto& [key, an] : channel_anims) all_anims.emplace_back(key.first, key.second, &an);
    std::erase_if(all_anims, [&](const auto& e) { return !t.index.count(std::get<0>(e)); });
    body.u32(static_cast<std::uint32_t>(all_anims.size()));
    for (const auto& [a, channel, an] : all_anims) {
        body.i32(t.index[a]);
        body.i32(channel);
        body.str(an->sequence ? name_text(an->sequence) : std::string());
        body.f32(an->frame);
        body.f32(an->rate);
        body.u8(an->looping ? 1 : 0);
        body.u8(an->playing ? 1 : 0);
    }
    for (const auto* pairs : {&touching_, &bumped_}) {
        std::vector<std::pair<Object*, Object*>> kept;
        for (const auto& p : *pairs)
            if (t.index.count(p.first) && t.index.count(p.second)) kept.push_back(p);
        body.u32(static_cast<std::uint32_t>(kept.size()));
        for (const auto& [a, b] : kept) {
            body.i32(t.index[a]);
            body.i32(t.index[b]);
        }
    }
    // Animation notifies (footsteps and such): the scripts add them once.
    {
        std::vector<std::pair<Object*, const std::vector<AnimNotifyEntry>*>> kept;
        for (const auto& [a, entries] : anim_notifies)
            if (t.index.count(a)) kept.emplace_back(a, &entries);
        body.u32(static_cast<std::uint32_t>(kept.size()));
        for (const auto& [a, entries] : kept) {
            body.i32(t.index[a]);
            body.u32(static_cast<std::uint32_t>(entries->size()));
            for (const auto& e : *entries) {
                body.str(e.sequence ? name_text(e.sequence) : std::string());
                body.f32(e.frame);
                body.f32(e.time);
                body.str(e.event ? name_text(e.event) : std::string());
                body.i32(e.object && t.index.count(e.object) ? t.index[e.object] : -1);
            }
        }
        std::vector<Object*> asked;
        for (Object* a : notifies_asked_)
            if (t.index.count(a)) asked.push_back(a);
        body.u32(static_cast<std::uint32_t>(asked.size()));
        for (Object* a : asked) body.i32(t.index[a]);
    }

    // Compress and write in the background (to a temporary file first, so a
    // failed write never leaves half a save in the slot). Reading the level
    // above is all that has to happen now; compressing took about as long
    // again, at every level's start.
    if (rt.log)
        rt.log("saved " + path_to_utf8(file.filename()) + ": " + map_name + ", " + std::to_string(t.objects.size()) + " objects (" +
               std::to_string(full.size()) + " with values), " + std::to_string(body.out.size() / 1024) + " KB before compression");
    save_queue().push([file, raw = std::move(body.out)] {
        mz_ulong packed_size = mz_compressBound(static_cast<mz_ulong>(raw.size()));
        std::string packed(packed_size, '\0');
        if (mz_compress2(reinterpret_cast<unsigned char*>(packed.data()), &packed_size,
                         reinterpret_cast<const unsigned char*>(raw.data()), static_cast<mz_ulong>(raw.size()), 6) != MZ_OK) {
            save_queue().error("could not compress the save " + path_to_utf8(file.filename()));
            return;
        }
        packed.resize(packed_size);
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        const std::filesystem::path temp = file.string() + ".tmp";
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out) {
                save_queue().error("cannot write " + path_to_utf8(temp));
                return;
            }
            Writer head;
            head.out.append(kMagic, sizeof kMagic);
            head.u32(kVersion);
            head.u64(raw.size());
            out.write(head.out.data(), static_cast<std::streamsize>(head.out.size()));
            out.write(packed.data(), static_cast<std::streamsize>(packed.size()));
            if (!out) {
                save_queue().error("cannot write " + path_to_utf8(temp));
                return;
            }
        }
        std::filesystem::rename(temp, file, ec);
        if (ec) save_queue().error("cannot write " + path_to_utf8(file) + ": " + ec.message());
    });
    return true;
}

bool World::load_game(const std::filesystem::path& file, const std::filesystem::path& maps_dir,
                      const std::map<std::string, Object*>& engine_objects, std::string& error) {
    std::string raw;
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            error = "no saved game " + path_to_utf8(file.filename());
            return false;
        }
        raw.assign(std::istreambuf_iterator<char>(in), {});
    }
    if (raw.size() < 20 || std::memcmp(raw.data(), kMagic, sizeof kMagic) != 0) {
        error = path_to_utf8(file.filename()) + " is not a Lapifors saved game";
        return false;
    }
    Reader head{raw, sizeof kMagic};
    if (head.u32() != kVersion) {
        error = path_to_utf8(file.filename()) + " was saved by another version of Lapifors";
        return false;
    }
    const std::uint64_t size = head.u64();
    if (size > (1u << 30)) {
        error = "saved game too large";
        return false;
    }
    std::string data(static_cast<std::size_t>(size), '\0');
    mz_ulong data_size = static_cast<mz_ulong>(size);
    if (mz_uncompress(reinterpret_cast<unsigned char*>(data.data()), &data_size, reinterpret_cast<const unsigned char*>(raw.data() + head.pos),
                      static_cast<mz_ulong>(raw.size() - head.pos)) != MZ_OK ||
        data_size != size) {
        error = path_to_utf8(file.filename()) + " is damaged";
        return false;
    }
    Reader r{data};
    const std::string saved_map = r.str();
    const double saved_time = r.f64();
    ticked_ = r.u8() != 0;

    // The map, fresh: its BSP and terrain, and its objects made anew.
    std::filesystem::path map_file;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(maps_dir, ec))
        if (iequals(path_to_utf8(e.path().stem()), saved_map) && iequals(path_to_utf8(e.path().extension()), ".unr")) map_file = e.path();
    if (map_file.empty()) {
        error = "the saved game's map " + saved_map + " is missing";
        return false;
    }
    const unreal::Package* pkg = rt.packages().open(map_file, error);
    if (!pkg) return false;
    auto lvl = unreal::read_level(*pkg, error);
    if (!lvl) return false;
    map_name = pkg->name_of_package();
    rt.level_package = map_name;
    {
        std::string merr;
        model = unreal::read_model(*pkg, lvl->model, merr);
    }
    rt.forget_package_objects(*pkg);

    // The objects, in two steps: find or make each, then (below) give them their values.
    const std::uint32_t count = r.count(5);
    std::vector<Object*> objects(count, nullptr);
    std::vector<std::pair<std::size_t, std::int32_t>> outers;
    std::size_t unresolved = 0;
    for (std::uint32_t i = 0; i < count && !r.bad; ++i) {
        const auto kind = static_cast<Kind>(r.u8());
        Object* o = nullptr;
        switch (kind) {
            case Kind::Export: {
                const std::string package = r.str();
                const std::int32_t ref = r.i32();
                const unreal::Package* p = iequals(package, map_name) ? pkg : rt.packages().get(package);
                if (p && ref > 0 && static_cast<std::size_t>(ref) <= p->exports().size()) o = rt.object_for(*p, ref);
                break;
            }
            case Kind::Made: {
                const std::string cls = r.str();
                const std::string name = r.str();
                outers.emplace_back(i, r.i32());
                if (Class* c = rt.find_class(cls)) o = rt.new_bare_object(c, nullptr, intern(name));
                break;
            }
            case Kind::Class: {
                const std::string cls = r.str();
                if (Class* c = rt.find_class(cls)) o = c->class_object;
                if (!o) {  // classes that exist only inside the engine
                    const auto dot = cls.rfind('.');
                    if (Class* c = rt.intrinsic_class(dot == std::string::npos ? cls : cls.substr(dot + 1))) o = c->class_object;
                }
                break;
            }
            case Kind::Defaults: {
                if (Class* c = rt.find_class(r.str())) o = c->defaults;
                break;
            }
            case Kind::Engine: {
                auto it = engine_objects.find(r.str());
                if (it != engine_objects.end()) o = it->second;
                break;
            }
            default: r.bad = true;
        }
        if (!o) ++unresolved;
        objects[i] = o;
    }
    for (const auto& [i, outer] : outers)
        if (objects[i] && outer >= 0 && static_cast<std::size_t>(outer) < objects.size()) objects[i]->outer = objects[static_cast<std::size_t>(outer)];

    // Their values, states and state code.
    std::vector<Object*> restarted_moves;
    const std::uint32_t full = r.count(14);
    for (std::uint32_t k = 0; k < full && !r.bad; ++k) {
        const std::int32_t i = r.i32();
        Object* o = i >= 0 && static_cast<std::size_t>(i) < objects.size() ? objects[static_cast<std::size_t>(i)] : nullptr;
        const std::uint32_t flags = r.u32();
        const std::string state = r.str();
        const bool code = r.u8() != 0;
        std::string node;
        std::uint32_t pc = 0;
        double sleep = 0;
        std::int32_t latent = 0;
        if (code) {
            node = r.str();
            pc = r.u32();
            sleep = r.f64();
            latent = r.i32();
        }
        const std::uint32_t props = r.count(10);
        if (o) {
            o->flags = flags;
            o->state = state.empty() || !o->cls ? nullptr : o->cls->find_state(intern(state));
            o->state_frame.reset();
            o->sleep_until = 0;
            o->latent_action = 0;
            if (code)
                if (Struct* s = find_code(rt, node); s && pc <= s->code.size()) {
                    auto frame = std::make_shared<Frame>(rt);
                    frame->self = o;
                    frame->node = s;
                    frame->pc = pc;
                    frame->state_code = true;
                    o->state_frame = frame;
                    o->sleep_until = sleep >= kForever ? sleep : saved_time + sleep;
                    o->latent_action = latent;
                    if (latent == kLatentMoveTo || latent == kLatentMoveToward) restarted_moves.push_back(o);
                }
        }
        // Saves from before "Name#N" wrote a shadowing property under its
        // plain name again: the second time a plain name and index come up,
        // it is the second property of that name.
        std::map<std::pair<std::string, std::int32_t>, int> plain_seen;
        for (std::uint32_t n = 0; n < props && !r.bad; ++n) {
            std::string name = r.str();
            const std::int32_t index = r.i32();
            Value v = read_value(r, objects);
            if (!o || !o->cls) continue;
            if (name.find('#') == std::string::npos)
                if (const int nth = ++plain_seen[{name, index}]; nth > 1) name += "#" + std::to_string(nth);
            Property* p = saved_property(*o->cls, name);
            if (p && index >= 0 && index < p->array_dim) rt.property_ref(o, *p, index) = std::move(v);
        }
    }

    // The level.
    actors.clear();
    colliders_changed();
    const std::uint32_t n_actors = r.count(4);
    for (std::uint32_t k = 0; k < n_actors && !r.bad; ++k) {
        const std::int32_t i = r.i32();
        if (i >= 0 && static_cast<std::size_t>(i) < objects.size() && objects[static_cast<std::size_t>(i)])
            actors.push_back(objects[static_cast<std::size_t>(i)]);
    }
    Object** special[3] = {&level, &game, &world_info};
    for (Object** s : special) {
        const std::int32_t i = r.i32();
        *s = i >= 0 && static_cast<std::size_t>(i) < objects.size() ? objects[static_cast<std::size_t>(i)] : nullptr;
    }
    const std::uint32_t n_anims = r.count(18);
    for (std::uint32_t k = 0; k < n_anims && !r.bad; ++k) {
        const std::int32_t i = r.i32();
        const std::int32_t channel = r.i32();
        Anim an;
        const std::string seq = r.str();
        an.sequence = seq.empty() ? 0 : intern(seq);
        an.frame = r.f32();
        an.rate = r.f32();
        an.looping = r.u8() != 0;
        an.playing = r.u8() != 0;
        Object* a = i >= 0 && static_cast<std::size_t>(i) < objects.size() ? objects[static_cast<std::size_t>(i)] : nullptr;
        if (!a) continue;
        if (channel == 0) anims[a] = an;
        else channel_anims[{a, channel}] = an;
    }
    for (auto* pairs : {&touching_, &bumped_}) {
        pairs->clear();
        const std::uint32_t n = r.count(8);
        for (std::uint32_t k = 0; k < n && !r.bad; ++k) {
            const std::int32_t a = r.i32(), b = r.i32();
            if (a >= 0 && b >= 0 && static_cast<std::size_t>(a) < objects.size() && static_cast<std::size_t>(b) < objects.size() &&
                objects[static_cast<std::size_t>(a)] && objects[static_cast<std::size_t>(b)])
                pairs->insert({objects[static_cast<std::size_t>(a)], objects[static_cast<std::size_t>(b)]});
        }
    }
    auto object_at = [&](std::int32_t i) -> Object* {
        return i >= 0 && static_cast<std::size_t>(i) < objects.size() ? objects[static_cast<std::size_t>(i)] : nullptr;
    };
    anim_notifies.clear();
    const std::uint32_t n_notified = r.count(8);
    for (std::uint32_t k = 0; k < n_notified && !r.bad; ++k) {
        Object* a = object_at(r.i32());
        const std::uint32_t n = r.count(20);
        for (std::uint32_t j = 0; j < n && !r.bad; ++j) {
            AnimNotifyEntry e;
            const std::string seq = r.str();
            e.sequence = seq.empty() ? 0 : intern(seq);
            e.frame = r.f32();
            e.time = r.f32();
            const std::string ev = r.str();
            e.event = ev.empty() ? 0 : intern(ev);
            e.object = object_at(r.i32());
            if (a) anim_notifies[a].push_back(e);
        }
    }
    notifies_asked_.clear();
    const std::uint32_t n_asked = r.count(4);
    for (std::uint32_t k = 0; k < n_asked && !r.bad; ++k)
        if (Object* a = object_at(r.i32())) notifies_asked_.insert(a);
    if (r.bad) {
        error = path_to_utf8(file.filename()) + " is damaged";
        return false;
    }
    if (unresolved && rt.log) rt.log("load: " + std::to_string(unresolved) + " saved objects could not be found again");

    rt.time = saved_time;
    begun_play = true;
    if (level) {
        prop(level, "LevelAction") = Value::byte(0);
        prop(level, "TimeSeconds") = Value::flt(static_cast<float>(rt.time));
    }
    build_mesh_collision(*pkg, lvl->actors);
    // Movers waiting in FinishInterpolation, and AI moves under way.
    for (Object* a : actors)
        if (is_mover(a) && a->sleep_until >= kForever) waiting_interpolation_.insert(a);
    for (Object* c : restarted_moves) {
        Object* pawn = prop(c, "Pawn").o;
        if (!pawn) {
            c->latent_action = 0;
            continue;
        }
        Object* target = c->latent_action == kLatentMoveToward ? prop(c, "MoveTarget").o : nullptr;
        unreal::Vec3 dest{};
        const Value& d = prop(c, target ? "Location" : "Destination");
        const Value& src = target ? prop(target, "Location") : d;
        for (std::size_t k = 0; k < 3 && k < src.elems.size(); ++k) dest[k] = src.elems[k].as_float();
        if (c->latent_action == kLatentMoveToward && !target) {
            c->latent_action = 0;
            continue;
        }
        start_move(c, target, dest, 0);
    }
    // Bone attachments: as in Unreal, an actor's Base and AttachmentBone say
    // what it rides on (Harry's wand on his hand).
    bone_attachments.clear();
    for (Object* a : actors)
        if (Object* base = prop(a, "Base").o; base && prop(a, "AttachmentBone").i != 0 && !prop(a, "bDeleteMe").as_bool())
            bone_attachments[a] = base;
    place_bone_attachments();
    for (Object* a : std::vector<Object*>(actors))
        if (!prop(a, "bDeleteMe").as_bool()) rt.call(a, "PostLoadGame", {Value::boolean(true)});
    if (rt.log)
        rt.log("loaded " + path_to_utf8(file.filename()) + ": " + map_name + ", " + std::to_string(actors.size()) + " actors, time " +
               std::to_string(static_cast<int>(rt.time)) + " s");
    return true;
}

std::vector<std::string> save_files_settled() { return save_queue().settle(); }

void queue_save_file_work(std::function<std::string()> job) {
    save_queue().push([job = std::move(job)] {
        if (std::string e = job(); !e.empty()) save_queue().error(std::move(e));
    });
}

}  // namespace lapifors::vm
