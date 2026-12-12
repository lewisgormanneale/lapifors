// `lapifors vm`: link the game's script classes and run script functions.

#include "app/commands.h"

#include <algorithm>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <map>
#include <optional>
#include <tuple>
#include <string>
#include <string_view>
#include <vector>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/bsp_trace.h"
#include "unreal/model.h"
#include "unreal/package.h"
#include "platform/png.h"
#include "vm/canvas.h"
#include "vm/decompile.h"
#include "vm/game_engine.h"
#include "vm/gui.h"
#include "vm/raster.h"
#include "vm/natives.h"
#include "vm/particles.h"
#include "vm/fluid.h"
#include "app/particle_draw.h"
#include "app/actor_draw.h"
#include "render/types.h"
#include "app/material_switches.h"
#include "app/gamepad.h"
#include "app/observer.h"
#include "scene/actor_mesh.h"
#include "scene/level_scene.h"
#include "scene/static_mesh_parts.h"
#include "scene/soft_raster.h"
#include "vm/runtime.h"
#include "vm/world.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;

// --probe: what a trace from a point (straight down unless given an offset)
// meets, by kind of geometry.
void probe_trace(vm::World& world, const unreal::Vec3& p, const unreal::Vec3& d) {
    const unreal::Vec3 end{p[0] + d[0], p[1] + d[1], p[2] + d[2]};
    std::printf("probe:     (%.0f %.0f %.0f)%s\n", p[0], p[1], p[2],
                world.model && unreal::bsp_point_solid(*world.model, p) ? " starts in BSP solid" : "");
    if (world.model && std::getenv("LAPIFORS_BSP_PATH")) {
        const auto& m = *world.model;
        std::int32_t node = 0;
        for (std::size_t steps = 0; steps <= m.nodes.size() && node >= 0 && static_cast<std::size_t>(node) < m.nodes.size(); ++steps) {
            const auto& n = m.nodes[static_cast<std::size_t>(node)];
            const float sd = n.plane[0] * p[0] + n.plane[1] * p[1] + n.plane[2] * p[2] - n.plane[3];
            const std::uint32_t pf = n.surf >= 0 && static_cast<std::size_t>(n.surf) < m.surfs.size() ? m.surfs[static_cast<std::size_t>(n.surf)].poly_flags : 0;
            std::printf("  node %d side %.1f flags %02x verts %u surf %d polyflags %08x zones %u/%u leaf %d/%d\n", node, sd, n.flags, n.num_vertices, n.surf, pf, n.zone[0], n.zone[1], n.leaf[0], n.leaf[1]);
            node = sd >= 0 ? n.front : n.back;
        }
    }
    auto show = [](const char* what, const std::optional<unreal::BspHit>& h) {
        if (h) std::printf("           %-12s hit (%.1f %.1f %.1f) normal (%.2f %.2f %.2f) node %d owner %u\n", what, h->location[0], h->location[1], h->location[2], h->normal[0],
                           h->normal[1], h->normal[2], h->node, h->owner);
        else std::printf("           %-12s no hit\n", what);
    };
    if (world.model) {
        show("bsp", unreal::bsp_line_trace(*world.model, p, end, false));
        show("bsp-through", unreal::bsp_line_trace(*world.model, p, end, true));
    }
    const auto mesh_hit = world.mesh_collision.line_trace(p, end, [](std::uint32_t) { return false; });
    show("meshes", mesh_hit);
    if (mesh_hit && world.collision_owner(mesh_hit->owner))
        std::printf("           (of %s)\n", world.rt.describe(vm::Value::object(world.collision_owner(mesh_hit->owner))).c_str());
    vm::Object* mover = nullptr;
    show("all", world.trace(p, end, &mover));
    if (mover) std::printf("           mover %s\n", world.rt.describe(vm::Value::object(mover)).c_str());
}

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors vm <system folder> --link-all\n"
                 "       lapifors vm <system folder> --call Package.Class.Function [ARG...]\n"
                 "       lapifors vm <system folder> --map MAP.unr [--seconds S] [--dump CLASS]\n"
                 "       lapifors vm <system folder> --boot MAP.unr [--seconds S] [--size WxH] [--mouse X,Y]\n"
                 "                                     [--click X,Y,SECONDS] [--key CODE,FROM,TO] [--screenshot FILE] [--list]\n"
                 "                                     [--dump CLASS] [--debug-console] [--dev-tools]\n"
                 "                                     [--skip-cutscenes] [--actors] [--world-shot FILE]\n"
                 "                                     [--track] [--warp X,Y,Z,T] [--look DX,DY,FROM,TO] [--exec T,COMMAND]\n"
                 "                                     [--look-at ACTOR[,DISTANCE]] [--aim T,ACTOR] [--route T,A+B..] [--sounds] [--trigger T,EVENT]\n"
                 "                                     [--goto T,ACTOR,STATE] [--pad BUTTON,FROM,TO] [--stick left|right,X,Y,FROM,TO]\n"
                 "                                     [--shot-at SECONDS,FILE] [--menu-tree] [--probe X,Y,Z,T[,DX,DY,DZ]]\n"
                 "                                     [--observe FILE] [--watch ACTOR|CLASS] [--sample T,ACTOR.Prop] [--sample-every S]\n"
                 "                                     [--react T0,T1,ACTOR,STATE,TARGET[,KEY[,DEGREES[,HOLD]]]]\n"
                 "       lapifors vm <system folder> --defaults Package.Class|Package.Object\n"
                 "       lapifors vm <system folder> --decompile Package[.Class[.Function|.State]]\n"
                 "       lapifors vm <system folder> --audit\n"
                 "\n"
                 "--link-all links every script class (properties, functions, states and\n"
                 "default properties) and reports any that fail.\n"
                 "--call runs a function on the class's default object; each ARG is passed\n"
                 "as an int, float or string to match the parameter.\n"
                 "--map loads a map's actors, starts play and runs S seconds of game time,\n"
                 "then lists the native functions the scripts needed that are not\n"
                 "implemented yet. --dump prints the actors of a class afterwards.\n"
                 "--boot runs the game as the engine would (player, console, menus) and can\n"
                 "save the frame's 2D layer, drawn on the CPU, as a PNG; --list prints what\n"
                 "the frame draws. --world-shot saves the 3D world and its characters as\n"
                 "the player sees them, drawn on the CPU (no GPU needed); --actors lists\n"
                 "the skeletal meshes and the material each of their parts draws with.\n"
                 "--look-at (repeatable) also saves FILE-ACTOR.png, from in front of that actor.\n"
                 "LAPIFORS_REFERENCE_POSE=1 draws world shots' meshes unposed; LAPIFORS_ATTACH_LOG=1\n"
                 "prints where actors attached to bones are drawn.\n"
                 "Testing aids: --track prints where the player is twice a second, --warp\n"
                 "puts the player's pawn at X,Y,Z at time T, --look moves the mouse DX,DY\n"
                 "pixels a tick from FROM to TO seconds, --exec runs a console command at T,\n"
                 "--probe prints what a trace from X,Y,Z (down, or by DX,DY,DZ) meets at time T.\n"
                 "--trigger sends EVENT (as the level's TriggerEvent) at time T.\n"
                 "--goto puts the actor named ACTOR in state STATE at time T (a chest opening\n"
                 "as if a spell hit it, for instance).\n"
                 "--dev-tools turns on the F1 developer tools menu (key 112 opens it).\n"
                 "--dump '*' prints every actor.\n"
                 "LAPIFORS_TRACE=Fn1,Fn2 logs each call of those script functions\n"
                 "(load_object logs object loading).\n"
                 "--sounds prints, each second, the sounds playing: distance, radius and the\n"
                 "gain in each ear, as heard from the camera.\n"
                 "--decompile prints a class, function or state's compiled script as text.\n"
                 "--audit lists every native and event the packages declare and marks the\n"
                 "natives Lapifors does not implement (see docs/ENGINE_AUDIT.md).\n");
    return 1;
}

vm::Value parse_arg(const vm::Property& p, const std::string& text) {
    vm::Value v = p.default_value();
    switch (p.kind) {
        case vm::PropKind::Byte: case vm::PropKind::Int: v.i = std::atoi(text.c_str()); break;
        case vm::PropKind::Bool: v.i = iequals(text, "true") || text == "1"; break;
        case vm::PropKind::Float: v.f = static_cast<float>(std::atof(text.c_str())); break;
        case vm::PropKind::Name: v.i = vm::intern(text); break;
        default: v.s = text; v.type = vm::ValueType::String; break;
    }
    return v;
}

// Prints the properties of `o` that differ from its class defaults, and the
// same for objects it refers to that live inside it (scripted actions...).
void dump_object(vm::Runtime& rt, const vm::Object* o, int depth) {
    if (!o || !o->cls || depth > 2) return;
    const std::string indent(static_cast<std::size_t>(depth) * 4, ' ');
    std::printf("%s%s\n", indent.c_str(), rt.describe(vm::Value::object(const_cast<vm::Object*>(o))).c_str());
    if (o->state) std::printf("%s  (state %s)\n", indent.c_str(), vm::name_text(o->state->name).c_str());
    const vm::Object* defaults = o->cls->defaults;
    std::vector<const vm::Object*> inner;
    for (const vm::Property* p : o->cls->properties) {
        for (int i = 0; i < p->array_dim; ++i) {
            const auto slot = static_cast<std::size_t>(p->slot + i);
            if (slot >= o->props.size()) continue;
            const vm::Value& v = o->props[slot];
            const std::string text = rt.describe(v);
            if (defaults && slot < defaults->props.size() && rt.describe(defaults->props[slot]) == text) continue;
            std::string name = vm::name_text(p->name);
            if (p->array_dim > 1) name += "[" + std::to_string(i) + "]";
            std::printf("%s    %s = %s\n", indent.c_str(), name.c_str(), text.substr(0, 300).c_str());
            auto note = [&](const vm::Value& x) {
                // Objects that are not actors (scripted actions, materials...) are shown inline.
                static vm::Class* actor = rt.find_class("Engine", "Actor");
                if (x.type == vm::ValueType::Object && x.o && x.o != o && !x.o->as_class && x.o->cls && !x.o->is_a(actor) &&
                    (!x.o->source || x.o->source.pkg == o->source.pkg))
                    inner.push_back(x.o);
            };
            note(v);
            for (const auto& e : v.elems) note(e);
        }
    }
    for (const vm::Object* x : inner) dump_object(rt, x, depth + 1);
}


// The 3D view as `lapifors run` draws it (level, then skeletal-mesh actors
// with their Skins), rasterized on the CPU, for checking without a GPU.
bool save_world_shot(vm::Runtime& rt, vm::GameEngine& engine, const std::string& file, int w, int h,
                     const std::string& look_at, float distance, std::string& error) {
    auto v = engine.view();
    if (!look_at.empty()) {
        // A camera in front of the named actor, facing it, `distance` away.
        vm::Object* target = nullptr;
        for (vm::Object* a : engine.world().actors)
            if (iequals(vm::name_text(a->name), look_at)) target = a;
        if (!target) {
            error = "no actor named " + look_at;
            return false;
        }
        const vm::Value& loc = rt.prop(target, "Location");
        const vm::Value& rot = rt.prop(target, "Rotation");
        if (loc.elems.size() < 3 || rot.elems.size() < 3) {
            error = look_at + " has no location";
            return false;
        }
        const float yaw = static_cast<float>(rot.elems[1].as_int()) * 3.14159265f / 32768.0f;
        const float lift = distance * 0.3f;
        v.valid = true;
        v.location = {loc.elems[0].as_float() + std::cos(yaw) * distance, loc.elems[1].as_float() + std::sin(yaw) * distance,
                      loc.elems[2].as_float() + lift};
        v.rotation = {-std::atan2(lift - 20.0f, distance), yaw + 3.14159265f, 0};
        v.fov = 60;
    }
    if (!v.valid) {
        error = "the game has no view yet";
        return false;
    }
    auto level = scene::build_level_scene(engine.map_path(), error);
    if (!level) return false;
    update_material_switches(rt, *level, find_material_switches(rt, *level));
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    const float fov_y = render::unreal_fov_y(v.fov, aspect);
    const render::Mat4 projection = render::perspective(fov_y, aspect, 4.0f, 65536.0f);
    const render::Mat4 vp = render::multiply(projection, render::unreal_view(v.location, v.rotation[1], v.rotation[0]));
    scene::SoftRaster raster(w, h, {0, 0, 0});
    // Lumos surfaces (see lumos_opacity): by scene draw, hidden (-1) or the
    // opacity they are drawn with.
    std::map<std::size_t, float> lumos_draws;
    for (vm::Object* a : engine.world().actors)
        if (rt.prop(a, "LumosType").as_int() != 0) {
            const float opacity = actor_drawn(rt, a) ? lumos_opacity(engine.world(), a) : -1.0f;
            if (opacity < 1)
                if (auto it = level->actor_draws.find(std::string(vm::name_text(a->name))); it != level->actor_draws.end())
                    for (std::size_t d : it->second) lumos_draws[d] = opacity;
        }
    std::vector<render::Vertex> lumos_verts;
    auto draw_level = [&](const render::Mat4& view) {
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t di = 0; di < level->draws.size(); ++di) {
                const auto& d = level->draws[di];
                const auto& m = level->meshes[d.mesh];
                if (m.blend == unreal::BlendMode::Modulated) continue;
                if (auto lt = lumos_draws.find(di); lt != lumos_draws.end()) {
                    if (pass == 1 && lt->second >= 0) {
                        faded_vertices(lt->second, m.vertices, lumos_verts);
                        raster.draw(lumos_verts, m.indices,
                                    m.texture >= 0 ? &level->textures[static_cast<std::size_t>(m.texture)].image : nullptr,
                                    render::multiply(view, d.transform),
                                    m.blend == unreal::BlendMode::Translucent ? render::Blend::Translucent : render::Blend::Alpha);
                    }
                    continue;
                }
                if ((m.blend == unreal::BlendMode::Opaque || m.blend == unreal::BlendMode::Masked) != (pass == 0)) continue;
                raster.draw(m.vertices, m.indices, m.texture >= 0 ? &level->textures[static_cast<std::size_t>(m.texture)].image : nullptr,
                            render::multiply(view, d.transform), scene::render_blend(m.blend));
            }
    };
    // The sky zone first, as the eye would see it from there, then the level over it.
    if (const auto sky = scene::sky_eye(*level, v.location)) {
        draw_level(render::multiply(projection, render::unreal_view(*sky, v.rotation[1], v.rotation[0])));
        raster.clear_depth();
    }
    draw_level(vp);
    std::map<vm::Object*, std::optional<scene::ActorModel>> models;
    std::map<std::tuple<const unreal::Package*, unreal::ObjectRef, std::uint32_t>, std::optional<scene::ActorMaterial>> materials;
    std::vector<std::vector<render::Vertex>> posed;
    std::size_t drawn = 0;
    std::map<vm::Object*, std::pair<render::Mat4, std::vector<unreal::BoneTransform>>> placed;
    std::vector<unreal::BoneTransform> bones;
    std::map<vm::Object*, std::optional<std::vector<scene::StaticMeshPart>>> static_parts;
    const auto draw_actor = [&](vm::Object* a) {
        if (!actor_drawn(rt, a)) return;
        if (rt.prop(a, "DrawType").as_int() == 8) {
            // A static mesh actor the level's scene doesn't have (spawned at run time).
            vm::Object* sm = rt.prop(a, "StaticMesh").o;
            if (!sm || !sm->source || level->actor_draws.count(std::string(vm::name_text(a->name)))) return;
            auto pit = static_parts.find(sm);
            if (pit == static_parts.end()) {
                std::string merr;
                pit = static_parts.emplace(sm, scene::build_static_mesh_parts(rt.packages(), sm->source, merr)).first;
            }
            if (!pit->second) return;
            constexpr float kRotToRad = 3.14159265f / 32768.0f;
            std::array<float, 3> location{}, rotation{}, scale{1, 1, 1};
            const vm::Value& l = rt.prop(a, "Location");
            const vm::Value& r = rt.prop(a, "Rotation");
            const vm::Value& s3 = rt.prop(a, "DrawScale3D");
            for (std::size_t i = 0; i < 3; ++i) {
                if (i < l.elems.size()) location[i] = l.elems[i].as_float();
                if (i < r.elems.size()) rotation[i] = static_cast<float>(r.elems[i].as_int()) * kRotToRad;
                if (i < s3.elems.size()) scale[i] = s3.elems[i].as_float();
            }
            for (auto& c : scale) c *= rt.prop(a, "DrawScale").as_float();
            const render::Mat4 to_world = render::unreal_transform(location, rotation, scale);
            const render::Mat4 mvp = render::multiply(vp, to_world);
            const vm::Value& skins = rt.prop(a, "Skins");
            const float opacity = lumos_opacity(engine.world(), a);
            for (std::size_t p = 0; p < pit->second->size(); ++p) {
                const auto& part = (*pit->second)[p];
                unreal::ObjectHandle source = part.material;
                if (p < skins.elems.size() && skins.elems[p].o && skins.elems[p].o->source) source = skins.elems[p].o->source;
                auto key = std::make_tuple(source.pkg, source.ref, std::uint32_t{0});
                auto it = materials.find(key);
                if (it == materials.end()) {
                    std::string merr;
                    it = materials.emplace(key, source ? scene::load_actor_material(rt.packages(), source, 0, merr) : std::nullopt).first;
                }
                if (it->second && it->second->blend == unreal::BlendMode::Modulated) continue;
                if (opacity < 1) {
                    faded_vertices(opacity, part.vertices, lumos_verts);
                    raster.draw(lumos_verts, part.indices, it->second ? &it->second->image : nullptr, mvp,
                                    it->second && it->second->blend == unreal::BlendMode::Translucent ? render::Blend::Translucent
                                                                                                         : render::Blend::Alpha);
                    continue;
                }
                raster.draw(part.vertices, part.indices, it->second ? &it->second->image : nullptr, mvp,
                            it->second ? scene::render_blend(it->second->blend) : render::Blend::Opaque);
            }
            ++drawn;
            return;
        }
        if (rt.prop(a, "DrawType").as_int() != 2) return;
        vm::Object* mesh = rt.prop(a, "Mesh").o;
        if (!mesh || !mesh->source) return;
        auto mit = models.find(mesh);
        if (mit == models.end()) {
            std::string merr;
            mit = models.emplace(mesh, scene::build_actor_model(rt.packages(), mesh->source, merr)).first;
        }
        if (!mit->second) return;
        const scene::ActorModel& model = *mit->second;
        bool is_posed = false;
        static const bool reference_pose = std::getenv("LAPIFORS_REFERENCE_POSE") != nullptr;
        if (!reference_pose) {
            const auto layers = actor_anim_layers(engine.world(), a);
            if (!layers.empty()) is_posed = scene::pose_actor_layers(model, layers, posed, bones, actor_bone_turns(engine.world(), a));
        }
        if (!is_posed) bones = unreal::reference_pose(model.mesh);
        render::Mat4 to_world;
        vm::NameId bone_name = 0;
        if (vm::Object* base = attachment_base(rt, a, bone_name)) {
            const auto bp = placed.find(base);
            if (bp == placed.end()) return;
            const scene::ActorModel& base_model = *models.at(rt.prop(base, "Mesh").o);
            const int bone = scene::find_bone(base_model, vm::name_text(bone_name));
            if (bone < 0 || static_cast<std::size_t>(bone) >= bp->second.second.size()) return;
            to_world = attached_mesh_transform(rt, a, model.drawable, bp->second.first, bp->second.second[static_cast<std::size_t>(bone)]);
            if (std::getenv("LAPIFORS_ATTACH_LOG")) {
                const auto at = render::transform_point(to_world, {0, 0, 0});
                const auto bl = render::transform_point(bp->second.first, bp->second.second[static_cast<std::size_t>(bone)].translation);
                std::printf("attached %s on %s.%s: at %.0f %.0f %.0f (bone at %.0f %.0f %.0f)\n", rt.describe(vm::Value::object(a)).c_str(),
                            rt.describe(vm::Value::object(base)).c_str(), vm::name_text(bone_name).c_str(), at[0], at[1], at[2], bl[0], bl[1], bl[2]);
            }
        } else {
            to_world = actor_mesh_transform(rt, a, model.drawable);
        }
        placed[a] = {to_world, bones};
        const render::Mat4 mvp = render::multiply(vp, to_world);
        for (std::size_t p = 0; p < model.drawable.meshes.size(); ++p) {
            const unreal::ObjectHandle source = actor_part_material(rt, a, model.drawable, p);
            const std::uint32_t flags = model.drawable.poly_flags[p];
            auto key = std::make_tuple(source.pkg, source.ref, flags);
            auto it = materials.find(key);
            if (it == materials.end()) {
                std::string merr;
                it = materials.emplace(key, source ? scene::load_actor_material(rt.packages(), source, flags, merr) : std::nullopt).first;
            }
            if (it->second && it->second->blend == unreal::BlendMode::Modulated) continue;
            const auto& verts = is_posed && p < posed.size() ? posed[p] : model.drawable.meshes[p].vertices;
            const auto tint = actor_skin_tint(rt, a);
            raster.draw(neutral_tint(tint) ? verts : tinted(verts, tint), model.drawable.meshes[p].indices,
                        it->second ? &it->second->image : nullptr, mvp);
        }
        ++drawn;
    };
    std::vector<vm::Object*> attached;
    for (vm::Object* a : engine.world().actors) {
        vm::NameId bone = 0;
        if (attachment_base(rt, a, bone)) attached.push_back(a);
        else draw_actor(a);
    }
    for (int round = 0; round < 3 && !attached.empty(); ++round) {
        std::vector<vm::Object*> waiting;
        for (vm::Object* a : attached) {
            vm::NameId bone = 0;
            if (placed.count(attachment_base(rt, a, bone))) draw_actor(a);
            else waiting.push_back(a);
        }
        attached.swap(waiting);
    }
    // Water (fluid surfaces), textured by their first skin.
    if (engine.world().fluids) {
        std::vector<render::Vertex> verts;
        for (vm::Object* fluid : engine.world().fluids->surfaces()) {
            std::vector<std::uint32_t> indices;
            if (!engine.world().fluids->mesh(fluid, verts, indices)) continue;
            const vm::Value& skins = rt.prop(fluid, "Skins");
            vm::Object* skin = skins.elems.empty() ? nullptr : skins.elems[0].o;
            std::string merr;
            const auto mat = skin && skin->source ? scene::load_actor_material(rt.packages(), skin->source, 0, merr) : std::nullopt;
            if (std::getenv("LAPIFORS_PARTICLE_LOG"))
                std::printf("water: %s skin %s: %s\n", rt.describe(vm::Value::object(fluid)).c_str(),
                            rt.describe(vm::Value::object(skin)).c_str(), mat ? "loaded" : merr.c_str());
            raster.draw(verts, indices, mat ? &mat->image : nullptr, vp, mat ? scene::render_blend(mat->blend) : render::Blend::Opaque);
        }
    }
    // Particles, over everything, as the GPU draws them.
    std::size_t particles = 0;
    if (engine.world().particles) {
        std::array<float, 3> right{}, up{};
        vm::camera_axes(v.rotation[1], v.rotation[0], right, up);
        std::vector<render::Vertex> verts;
        std::vector<std::uint32_t> indices;
        std::map<std::pair<vm::Object*, render::Blend>, std::optional<scene::ActorMaterial>> textures;
        std::map<vm::Object*, std::optional<std::vector<scene::StaticMeshPart>>> meshes;
        std::map<unreal::ObjectHandle, std::optional<scene::ActorMaterial>> mesh_materials;
        for (const auto& d : engine.world().particles->draws()) {
            if (d.particles.empty()) continue;
            if (d.static_mesh) {
                auto mit = meshes.find(d.static_mesh);
                if (mit == meshes.end()) {
                    std::string merr;
                    mit = meshes.emplace(d.static_mesh, d.static_mesh->source ? scene::build_static_mesh_parts(rt.packages(), d.static_mesh->source, merr)
                                                                              : std::nullopt).first;
                }
                if (!mit->second) continue;
                for (const auto& part : *mit->second) {
                    auto mat = mesh_materials.find(part.material);
                    if (mat == mesh_materials.end()) {
                        std::string merr;
                        mat = mesh_materials.emplace(part.material, part.material ? scene::load_actor_material(rt.packages(), part.material, 0, merr)
                                                                                  : std::nullopt).first;
                    }
                    const render::Blend blend = mat->second ? scene::render_blend(mat->second->blend) : render::Blend::Opaque;
                    for (const auto& p : d.particles)
                        raster.draw(part.vertices, part.indices, mat->second ? &mat->second->image : nullptr,
                                    render::multiply(vp, mesh_particle_transform(d, p)), blend);
                }
                particles += d.particles.size();
                continue;
            }
            auto it = textures.find({d.texture, d.blend});
            if (it == textures.end()) {
                std::string terr;
                it = textures.emplace(std::make_pair(d.texture, d.blend), particle_texture(rt.packages(), d, terr)).first;
            }
            if (std::getenv("LAPIFORS_PARTICLE_LOG")) {
                const auto& p0 = d.particles.front();
                std::printf("particles: %zu of %d from %s (%s) at %.0f %.0f %.0f, size %.1f, rgba %.2f %.2f %.2f %.2f, texture %s, blend %d, direction %d, spin %.2f\n",
                            d.particles.size(), d.capacity, rt.describe(vm::Value::object(d.actor)).c_str(),
                            rt.describe(vm::Value::object(d.emitter)).c_str(), p0.location[0], p0.location[1], p0.location[2],
                            p0.size[0], p0.colour[0], p0.colour[1], p0.colour[2], p0.colour[3],
                            rt.describe(vm::Value::object(d.texture)).c_str(), static_cast<int>(d.blend), d.direction, p0.spin);
            }
            indices.clear();
            vm::particle_quads(d, v.location, right, up, verts, indices);
            raster.draw(verts, indices, it->second ? &it->second->image : nullptr, vp, d.blend);
            particles += d.particles.size();
        }
    }
    std::printf("world shot: %zu skeletal-mesh actors drawn, %zu particles\n", drawn, particles);
    if (!write_png(path_from_utf8(file), raster.rgba(), w, h)) {
        error = "cannot write " + file;
        return false;
    }
    return true;
}

}  // namespace

int run_vm(std::span<char*> args) {
    if (args.empty()) return usage();
    const fs::path system = path_from_utf8(args[0]);
    vm::Runtime rt(system);
    std::size_t messages = 0;
    // The verification harness's log (--observe), and the run's game time.
    app::Observer observer;
    float observe_t = 0;
    rt.log = [&](const std::string& m) {
        // Repeats of a message are counted, not printed.
        static std::map<std::string, int> seen;
        const int n = ++seen[m];
        if (n <= 20) observer.log(observe_t, m);
        if (n > 3) return;
        if (++messages <= 3000) std::printf("log: %s\n", m.c_str());
    };
    // LAPIFORS_TRACE=Fn1,Fn2 logs each call of those script functions.
    if (const char* t = std::getenv("LAPIFORS_TRACE")) {
        std::string_view list(t);
        while (!list.empty()) {
            const auto comma = list.find(',');
            rt.trace.insert(vm::intern(list.substr(0, comma)));
            list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
        }
    }
    vm::register_core_natives(rt);
    if (args.size() >= 2 && std::string_view(args[1]) == "--link-all") {
        std::vector<fs::path> files;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(system, ec))
            if (e.is_regular_file() && to_lower(path_to_utf8(e.path().extension())) == ".u") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        std::size_t failed = 0;
        for (const auto& f : files) {
            const std::string pkg_name = path_to_utf8(f.stem());
            const unreal::Package* pkg = rt.packages().get(pkg_name);
            if (!pkg) continue;
            for (std::size_t i = 0; i < pkg->exports().size(); ++i) {
                if (pkg->exports()[i].class_ref != 0) continue;
                const std::string cls = pkg->object_name(static_cast<unreal::ObjectRef>(i + 1));
                try {
                    if (!rt.find_class(pkg_name, cls)) throw std::runtime_error("not found");
                } catch (const std::exception& e) {
                    if (++failed <= 20) std::printf("FAIL  %s.%s: %s\n", pkg_name.c_str(), cls.c_str(), e.what());
                }
            }
        }
        const auto s = rt.stats();
        std::printf("linked:    %zu classes, %zu structs, %zu states, %zu functions; %zu objects\n", s.classes, s.structs,
                    s.states, s.functions, s.objects);
        std::printf("failed:    %zu\n", failed);
        return failed == 0 ? 0 : 1;
    }
    if (args.size() >= 2 && std::string_view(args[1]) == "--audit") {
        // Every native and event the script packages declare, and which
        // natives Lapifors does not implement (see docs/ENGINE_AUDIT.md).
        vm::register_engine_natives(rt);
        vm::register_canvas_natives(rt);
        vm::register_gui_natives(rt);
        vm::register_engine_loop_natives(rt);
        vm::GameEngine engine(rt);
        std::vector<fs::path> files;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(system, ec))
            if (e.is_regular_file() && to_lower(path_to_utf8(e.path().extension())) == ".u") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        std::size_t natives = 0, missing = 0, events = 0;
        auto report = [&](const std::string& pkg_name, vm::Function* fn) {
            if (fn->is(vm::kFuncNative)) {
                ++natives;
                const bool have = fn->is(vm::kFuncIterator) ? rt.iterator(*fn) != nullptr : rt.native(*fn) != nullptr;
                if (!have) ++missing;
                std::printf("native %s %s %s%s%s\n", have ? "ok     " : "MISSING", fn->path.c_str(), pkg_name.c_str(),
                            fn->is(vm::kFuncLatent) ? " latent" : "", fn->is(vm::kFuncIterator) ? " iterator" : "");
            } else if (fn->is(vm::kFuncEvent)) {
                ++events;
                std::printf("event  %s %s\n", fn->path.c_str(), pkg_name.c_str());
            }
        };
        for (const auto& f : files) {
            const std::string pkg_name = path_to_utf8(f.stem());
            const unreal::Package* pkg = rt.packages().get(pkg_name);
            if (!pkg) continue;
            for (std::size_t i = 0; i < pkg->exports().size(); ++i) {
                if (pkg->exports()[i].class_ref != 0) continue;
                const std::string cls_name = pkg->object_name(static_cast<unreal::ObjectRef>(i + 1));
                vm::Class* cls = nullptr;
                try {
                    cls = rt.find_class(pkg_name, cls_name);
                } catch (const std::exception&) {
                }
                if (!cls) continue;
                std::vector<vm::Function*> fns;
                for (auto& [n, fn] : cls->functions) fns.push_back(fn);
                for (auto& [n, st] : cls->states)
                    for (auto& [fn_name, fn] : st->functions) fns.push_back(fn);
                std::sort(fns.begin(), fns.end(), [](auto* a, auto* b) { return a->path < b->path; });
                for (vm::Function* fn : fns) report(pkg_name, fn);
            }
        }
        std::printf("natives:   %zu declared, %zu not implemented; events: %zu declared\n", natives, missing, events);
        return 0;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--map") {
        vm::register_engine_natives(rt);
        vm::World world(rt);
        float seconds = 0;
        std::string dump;
        for (std::size_t i = 3; i + 1 < args.size(); i += 2) {
            if (std::string_view(args[i]) == "--seconds") seconds = static_cast<float>(std::atof(args[i + 1]));
            else if (std::string_view(args[i]) == "--dump") dump = args[i + 1];
            else return usage();
        }
        std::string error;
        try {
            if (!world.load_map(path_from_utf8(args[2]), error)) {
                std::fprintf(stderr, "lapifors vm: %s\n", error.c_str());
                return 1;
            }
            std::printf("loaded:    %s, %zu actors, game %s\n", world.map_name.c_str(), world.actors.size(),
                        world.game && world.game->cls ? world.game->cls->path.c_str() : "none");
            const float dt = 1.0f / 30;
            for (float t = 0; t < seconds; t += dt) world.tick(dt);
            for (vm::Object* a : world.actors)
                if (!dump.empty() && a->cls && (dump == "*" || iequals(vm::name_text(a->cls->name), dump))) dump_object(rt, a, 0);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
            return 1;
        }
        std::printf("ran:       %.1f seconds, %zu actors now\n", rt.time, world.actors.size());
        const auto missing = rt.missing_natives();
        std::printf("missing natives: %zu\n", missing.size());
        for (std::size_t i = 0; i < missing.size() && i < 40; ++i)
            std::printf("  %6zu  %s\n", missing[i].second, missing[i].first.c_str());
        return 0;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--call") {
        std::string target = args[2];
        const auto last = target.rfind('.');
        if (last == std::string::npos) return usage();
        const std::string cls_name = target.substr(0, last), fn_name = target.substr(last + 1);
        vm::Class* cls = nullptr;
        try {
            cls = rt.find_class(cls_name);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
            return 1;
        }
        if (!cls) {
            std::fprintf(stderr, "lapifors vm: no class %s\n", cls_name.c_str());
            return 1;
        }
        vm::Function* fn = rt.find_function(cls->defaults, vm::intern(fn_name));
        if (!fn) {
            std::fprintf(stderr, "lapifors vm: %s has no function %s\n", cls_name.c_str(), fn_name.c_str());
            return 1;
        }
        std::vector<vm::Value> values;
        for (std::size_t i = 3; i < args.size() && i - 3 < fn->params.size(); ++i)
            values.push_back(parse_arg(*fn->params[i - 3], args[i]));
        try {
            vm::Value r = rt.call(cls->defaults, fn, values);
            std::printf("result:    %s\n", rt.describe(r).c_str());
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
            return 1;
        }
        return 0;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--boot") {
        // The whole engine: map, player, console and menus, drawn on the CPU.
        float seconds = 0;
        int w = 640, h = 480;
        std::string shot, dump;
        bool list = false;
        std::vector<std::pair<float, float>> mouse;
        struct Click { float x, y, t; };
        std::vector<Click> clicks;
        // A key held from t0 to t1 (Unreal key code, e.g. 87 for W).
        struct Hold { int key; float t0, t1; bool down = false, done = false; };
        std::vector<Hold> holds;
        // A virtual game controller: a button held from t0 to t1, or a stick
        // pushed to (x, y) from t0 to t1 (read as a real one would be).
        struct PadHold { std::string name; float x = 0, y = 0, t0 = 0, t1 = 0; };
        std::vector<PadHold> pad_holds;
        bool actors = false;
        std::string world_shot;
        std::vector<std::pair<std::string, float>> look_ats;  // actor, distance
        bool debug_console = false, skip_cutscenes = false, track = false, sounds = false, dev_tools = false;
        // Puts the player's pawn at a place at a time (a testing shortcut).
        struct Warp { float x, y, z, t; bool done = false; };
        std::vector<Warp> warps;
        struct Probe { float x, y, z, t, dx = 0, dy = 0, dz = -4000; bool done = false; };
        std::vector<Probe> probes;  // --probe: what a trace from a point meets, at a time
        // Console commands run at a time ("--exec 60,summon x").
        std::vector<std::pair<float, std::string>> execs;
        std::vector<std::pair<float, std::string>> triggers;
        std::vector<std::pair<float, std::string>> gotos;  // "ACTOR,STATE"
        // Mouse look: pixels per tick from t0 to t1.
        struct Look { float dx, dy, t0, t1; };
        std::vector<Look> looks;
        // --aim T,ACTOR: from T for 1.5 s, move the mouse so the view turns
        // toward that actor (a testing aid for casting at named targets).
        std::vector<std::pair<float, std::string>> aims;
        // --route T,A+B+C: from T, hold forward and turn toward actor A until
        // the player's pawn is within 64 units of it, then B, and so on.
        struct Route { float t; std::vector<std::string> marks; std::size_t next = 0; bool down = false; float best = 1e9f, since = 0; int level = -1; };
        std::vector<Route> routes;
        // Pictures taken during the run ("--shot-at 20,menu.png"), each with
        // the open menu's controls listed when --menu-tree is given.
        std::vector<std::pair<float, std::string>> shots_at;
        bool menu_tree = false;
        // The verification harness (docs/VERIFICATION.md): --observe FILE
        // writes the observation log, --watch NAME follows an actor or class,
        // --sample T,ACTOR.Prop logs a property at a time, --sample-every S.
        // --react T0,T1,ACTOR,STATE,TARGET[,KEY[,DEGREES[,HOLD]]]: from T0 to T1,
        // whenever ACTOR is in STATE (something the player can see, such as an
        // opened crate), turn the view onto TARGET and press KEY (1, fire, by
        // default) once aimed within DEGREES (1.5 by default; the spell cursor
        // locks on from a little way off), holding it HOLD seconds (0.8 by
        // default; a quick click casts sooner), as a player reacting to it would.
        // ACTOR may name a class (the first of its actors in STATE); TARGET
        // may be "self" (that actor) or "pawn" (its Pawn, for a controller).
        struct React { float t0, t1; std::string actor, state, target; int key = 1; float tolerance = 1.5f; float hold = 0.8f; float pressed = -1, until = 0; };
        std::vector<React> reacts;
        std::string observe_file;
        std::vector<std::string> watch;
        std::vector<std::pair<float, std::string>> samples;
        float sample_every = 0.5f;
        for (std::size_t i = 3; i < args.size(); i += 2) {
            const std::string_view opt = args[i];
            if (opt == "--list") { list = true; --i; continue; }
            if (opt == "--actors") { actors = true; --i; continue; }
            if (opt == "--debug-console") { debug_console = true; --i; continue; }
            if (opt == "--dev-tools") { dev_tools = true; --i; continue; }
            if (opt == "--skip-cutscenes") { skip_cutscenes = true; --i; continue; }
            if (opt == "--sounds") { sounds = true; --i; continue; }
            if (opt == "--track") { track = true; --i; continue; }
            if (opt == "--menu-tree") { menu_tree = true; --i; continue; }
            if (i + 1 >= args.size()) return usage();
            if (opt == "--seconds") seconds = static_cast<float>(std::atof(args[i + 1]));
            else if (opt == "--screenshot") shot = args[i + 1];
            else if (opt == "--world-shot") world_shot = args[i + 1];
            else if (opt == "--look-at") {
                std::string name = args[i + 1];
                float distance = 150;
                if (auto comma = name.find(','); comma != std::string::npos) {
                    distance = static_cast<float>(std::atof(name.c_str() + comma + 1));
                    name.resize(comma);
                }
                look_ats.emplace_back(name, distance);
            }
            else if (opt == "--dump") dump = args[i + 1];
            else if (opt == "--size" && std::sscanf(args[i + 1], "%dx%d", &w, &h) == 2) {}
            else if (opt == "--mouse") {
                float x = 0, y = 0;
                if (std::sscanf(args[i + 1], "%f,%f", &x, &y) == 2) mouse.emplace_back(x, y);
            } else if (opt == "--key") {
                Hold k{};
                if (std::sscanf(args[i + 1], "%d,%f,%f", &k.key, &k.t0, &k.t1) == 3) holds.push_back(k);
                else return usage();
            } else if (opt == "--pad" || opt == "--stick") {
                // --pad NAME,T0,T1 (a, b, x, y, start, back, lb, rb, lt, rt, up,
                // down, left, right, rs); --stick left|right,X,Y,T0,T1.
                const std::string text = args[i + 1];
                PadHold ph;
                const auto comma = text.find(',');
                if (comma == std::string::npos) return usage();
                ph.name = text.substr(0, comma);
                const char* rest = text.c_str() + comma + 1;
                const bool ok = opt == "--pad" ? std::sscanf(rest, "%f,%f", &ph.t0, &ph.t1) == 2
                                               : std::sscanf(rest, "%f,%f,%f,%f", &ph.x, &ph.y, &ph.t0, &ph.t1) == 4;
                if (!ok) return usage();
                if (opt == "--stick") ph.name = "stick:" + ph.name;
                pad_holds.push_back(ph);
            } else if (opt == "--warp") {
                Warp wp{};
                if (std::sscanf(args[i + 1], "%f,%f,%f,%f", &wp.x, &wp.y, &wp.z, &wp.t) == 4) warps.push_back(wp);
                else return usage();
            } else if (opt == "--probe") {
                Probe pb{};
                const int n = std::sscanf(args[i + 1], "%f,%f,%f,%f,%f,%f,%f", &pb.x, &pb.y, &pb.z, &pb.t, &pb.dx, &pb.dy, &pb.dz);
                if (n == 4 || n == 7) probes.push_back(pb);
                else return usage();
            } else if (opt == "--aim") {
                const std::string text = args[i + 1];
                const auto comma = text.find(',');
                if (comma == std::string::npos) return usage();
                aims.emplace_back(static_cast<float>(std::atof(text.c_str())), text.substr(comma + 1));
            } else if (opt == "--route") {
                const std::string text = args[i + 1];
                const auto comma = text.find(',');
                if (comma == std::string::npos) return usage();
                Route r{static_cast<float>(std::atof(text.c_str())), {}};
                for (std::size_t at = comma + 1; at <= text.size();) {
                    const auto plus = std::min(text.find('+', at), text.size());
                    if (plus > at) r.marks.push_back(text.substr(at, plus - at));
                    at = plus + 1;
                }
                routes.push_back(std::move(r));
            } else if (opt == "--look") {
                Look lk{};
                if (std::sscanf(args[i + 1], "%f,%f,%f,%f", &lk.dx, &lk.dy, &lk.t0, &lk.t1) == 4) looks.push_back(lk);
                else return usage();
            } else if (opt == "--exec") {
                const std::string text = args[i + 1];
                const auto comma = text.find(',');
                if (comma == std::string::npos) return usage();
                execs.emplace_back(static_cast<float>(std::atof(text.c_str())), text.substr(comma + 1));
            } else if (opt == "--goto") {
                const std::string text = args[i + 1];
                const auto comma = text.find(',');
                if (comma == std::string::npos || text.find(',', comma + 1) == std::string::npos) return usage();
                gotos.emplace_back(static_cast<float>(std::atof(text.c_str())), text.substr(comma + 1));
            } else if (opt == "--trigger") {
                const std::string text = args[i + 1];
                const auto comma = text.find(',');
                if (comma == std::string::npos) return usage();
                triggers.emplace_back(static_cast<float>(std::atof(text.c_str())), text.substr(comma + 1));
            } else if (opt == "--shot-at") {
                const std::string text = args[i + 1];
                const auto comma = text.find(',');
                if (comma == std::string::npos) return usage();
                shots_at.emplace_back(static_cast<float>(std::atof(text.c_str())), text.substr(comma + 1));
            } else if (opt == "--react") {
                std::vector<std::string> f;
                const std::string text = args[i + 1];
                for (std::size_t at = 0; at <= text.size();) {
                    const auto c = std::min(text.find(',', at), text.size());
                    f.push_back(text.substr(at, c - at));
                    at = c + 1;
                }
                if (f.size() < 5) return usage();
                React r{static_cast<float>(std::atof(f[0].c_str())), static_cast<float>(std::atof(f[1].c_str())), f[2], f[3], f[4]};
                if (f.size() > 5) r.key = std::atoi(f[5].c_str());
                if (f.size() > 6) r.tolerance = static_cast<float>(std::atof(f[6].c_str()));
                if (f.size() > 7) r.hold = static_cast<float>(std::atof(f[7].c_str()));
                reacts.push_back(r);
            } else if (opt == "--observe") {
                observe_file = args[i + 1];
            } else if (opt == "--watch") {
                watch.emplace_back(args[i + 1]);
            } else if (opt == "--sample-every") {
                sample_every = static_cast<float>(std::atof(args[i + 1]));
            } else if (opt == "--sample") {
                const std::string text = args[i + 1];
                const auto comma = text.find(',');
                if (comma == std::string::npos || text.find('.', comma) == std::string::npos) return usage();
                samples.emplace_back(static_cast<float>(std::atof(text.c_str())), text.substr(comma + 1));
            } else if (opt == "--click") {
                Click c{};
                if (std::sscanf(args[i + 1], "%f,%f,%f", &c.x, &c.y, &c.t) == 3) clicks.push_back(c);
                else return usage();
            } else return usage();
        }
        vm::register_engine_natives(rt);
        vm::register_canvas_natives(rt);
        vm::register_gui_natives(rt);
        vm::register_engine_loop_natives(rt);
        try {
            vm::GameEngine engine(rt);
            if (debug_console) engine.enable_debug_console();
            if (skip_cutscenes) engine.allow_any_cutscene_skip();
            engine.dev_tools().enabled = dev_tools;
            // No audio device here: report the music the game asks for.
            engine.on_music_play = [&](int handle, const media::AudioClip& clip, float fade_in, bool loop) {
                std::printf("music:     %d starts (%.1f s, %d Hz, fade in %.1f s%s) at %.1f s\n", handle, clip.seconds(),
                            clip.sample_rate, fade_in, loop ? ", looping" : "", rt.time);
            };
            engine.on_music_stop = [&](int handle, float fade_out) {
                std::printf("music:     %d stops (fade out %.1f s) at %.1f s\n", handle, fade_out, rt.time);
            };
            std::string error;
            if (!observe_file.empty() && !observer.open(observe_file, watch, sample_every)) {
                std::fprintf(stderr, "lapifors vm: cannot write %s\n", observe_file.c_str());
                return 1;
            }
            if (observer.active())
                engine.on_sound = [&](const vm::SoundRequest& r) { observer.sound(observe_t, rt, r, engine.sound().listener()); };
            if (!engine.start(path_from_utf8(args[2]), error)) {
                std::fprintf(stderr, "lapifors vm: %s\n", error.c_str());
                return 1;
            }
            std::printf("started:   %s, player %s\n", engine.world().map_name.c_str(),
                        rt.describe(vm::Value::object(engine.player())).c_str());
            // LAPIFORS_VM_FPS: ticks per game second (30 by default; fewer runs
            // long tests faster, at coarser steps).
            const char* fps_env = std::getenv("LAPIFORS_VM_FPS");
            const float dt = 1.0f / std::clamp(fps_env ? static_cast<float>(std::atof(fps_env)) : 30.0f, 5.0f, 240.0f);
            vm::DrawList frame;
            // LAPIFORS_BLEND_CHECK=1: after every tick, draw-blend the world
            // part way back to the tick before and check it all goes back.
            const bool blend_check = std::getenv("LAPIFORS_BLEND_CHECK") != nullptr;
            engine.blend_frames = blend_check;
            vm::GameEngine::BlendCheck blend_totals;
            std::size_t next_click = 0;
            std::sort(clicks.begin(), clicks.end(), [](const Click& a, const Click& b) { return a.t < b.t; });
            // The virtual controller, if the run uses one.
            app::Gamepad gamepad;
            SDL_Joystick* virtual_pad = nullptr;
            float pad_x = static_cast<float>(w) / 2, pad_y = static_cast<float>(h) / 2;
            if (!pad_holds.empty() && SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
                SDL_VirtualJoystickDesc desc;
                SDL_INIT_INTERFACE(&desc);
                desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
                desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
                desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
                desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
                desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
                desc.name = "Lapifors test controller";
                if (const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc)) virtual_pad = SDL_OpenJoystick(id);
                if (!virtual_pad) std::fprintf(stderr, "vm: no virtual controller: %s\n", SDL_GetError());
            }
            for (float t = 0; t < seconds; t += dt) {
                observe_t = t;
                for (auto& [when, what] : samples)
                    if (when >= 0 && t >= when) {
                        when = -1;
                        const std::string name = what.substr(0, what.find('.'));
                        const std::string prop = what.substr(what.find('.') + 1);
                        vm::Object* target = nullptr;
                        for (vm::Object* a : engine.world().actors)
                            if (iequals(vm::name_text(a->name), name)) target = a;
                        // "Player" names the player's pawn, "Controller" its controller.
                        if (iequals(name, "Controller")) target = engine.player();
                        if (iequals(name, "PlayerInput") && engine.player()) target = rt.prop(engine.player(), "PlayerInput").o;
                        if (iequals(name, "Player") && engine.player()) target = rt.prop(engine.player(), "Pawn").o;
                        bool found = target && target->cls && target->cls->find_property(vm::intern(prop));
                        observer.prop(t, name, prop, found ? rt.describe(rt.prop(target, prop)) : "", found);
                    }
                while (next_click < clicks.size() && clicks[next_click].t <= t) {
                    const Click& c = clicks[next_click++];
                    // The menus see the pointer arrive, then a left-button press and release.
                    vm::DrawList scratch;
                    engine.draw(w, h, scratch);  // lays out the menus at this size
                    engine.mouse_move(c.x, c.y);
                    vm::Object* under = engine.gui().control_under(c.x, c.y);
                    std::printf("click:     %.0f,%.0f at %.2f s on %s\n", c.x, c.y, t, rt.describe(vm::Value::object(under)).c_str());
                    if (under)
                        for (const vm::Property* p : under->cls->properties)
                            if (p->kind == vm::PropKind::Delegate && under->props[static_cast<std::size_t>(p->slot)].i)
                                std::printf("           %s = %s\n", vm::name_text(p->name).c_str(),
                                            rt.describe(under->props[static_cast<std::size_t>(p->slot)]).c_str());
                    engine.key_event(0x01, 1);
                    engine.key_event(0x01, 3);
                    observer.input(t, "click " + std::to_string(static_cast<int>(c.x)) + "," + std::to_string(static_cast<int>(c.y)));
                }
                for (auto& k : holds) {
                    if (!k.down && !k.done && t >= k.t0) {
                        engine.key_event(k.key, 1);
                        k.down = true;
                        observer.input(t, "key down " + std::to_string(k.key));
                    }
                    if (k.down && t >= k.t1) {
                        engine.key_event(k.key, 3);
                        k.down = false;
                        k.done = true;
                        observer.input(t, "key up " + std::to_string(k.key));
                    }
                }
                if (virtual_pad) {
                    static const std::map<std::string, int> kButtons = {
                        {"a", SDL_GAMEPAD_BUTTON_SOUTH}, {"b", SDL_GAMEPAD_BUTTON_EAST}, {"x", SDL_GAMEPAD_BUTTON_WEST},
                        {"y", SDL_GAMEPAD_BUTTON_NORTH}, {"start", SDL_GAMEPAD_BUTTON_START}, {"back", SDL_GAMEPAD_BUTTON_BACK},
                        {"lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {"rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
                        {"up", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
                        {"left", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
                        {"rs", SDL_GAMEPAD_BUTTON_RIGHT_STICK}};
                    std::map<int, bool> buttons;
                    float axes[SDL_GAMEPAD_AXIS_COUNT] = {};
                    for (const PadHold& ph : pad_holds) {
                        const bool on = t >= ph.t0 && t < ph.t1;
                        if (auto it = kButtons.find(ph.name); it != kButtons.end()) buttons[it->second] |= on;
                        else if (ph.name == "lt" && on) axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 1;
                        else if (ph.name == "rt" && on) axes[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = 1;
                        else if (ph.name == "stick:left" && on) axes[SDL_GAMEPAD_AXIS_LEFTX] = ph.x, axes[SDL_GAMEPAD_AXIS_LEFTY] = ph.y;
                        else if (ph.name == "stick:right" && on) axes[SDL_GAMEPAD_AXIS_RIGHTX] = ph.x, axes[SDL_GAMEPAD_AXIS_RIGHTY] = ph.y;
                    }
                    for (const auto& [b, on] : buttons) SDL_SetJoystickVirtualButton(virtual_pad, b, on);
                    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
                        SDL_SetJoystickVirtualAxis(virtual_pad, a, static_cast<Sint16>(std::clamp(axes[a], -1.0f, 1.0f) * 32767));
                    gamepad.update(engine, engine.enhanced().settings.controller, dt, pad_x, pad_y, w, h);
                    engine.enhanced().controller_prompts = engine.enhanced().settings.controller && gamepad.connected();
                }
                vm::Object* pawn = engine.player() ? rt.prop(engine.player(), "Pawn").o : nullptr;
                for (auto& wp : warps)
                    if (!wp.done && t >= wp.t && pawn) {
                        wp.done = true;
                        vm::Value& l = rt.prop(pawn, "Location");
                        if (l.elems.size() >= 3) l.elems[0] = vm::Value::flt(wp.x), l.elems[1] = vm::Value::flt(wp.y), l.elems[2] = vm::Value::flt(wp.z);
                        observer.input(t, "warp (shortcut)");
                        std::printf("warp:      %s to (%.0f %.0f %.0f) at %.2f s\n", rt.describe(vm::Value::object(pawn)).c_str(), wp.x, wp.y, wp.z, t);
                    }
                for (auto& pb : probes)
                    if (!pb.done && t >= pb.t) {
                        pb.done = true;
                        probe_trace(engine.world(), {pb.x, pb.y, pb.z}, {pb.dx, pb.dy, pb.dz});
                    }
                for (auto& [when, command] : execs)
                    if (when >= 0 && t >= when) {
                        when = -1;
                        observer.input(t, "exec " + command);
                        std::printf("exec:      %s at %.2f s -> %s\n", command.c_str(), t,
                                    rt.console_command ? rt.console_command(command).c_str() : "(no console)");
                    }
                for (auto& [when, event] : triggers)
                    if (when >= 0 && t >= when && engine.world().level) {
                        when = -1;
                        std::printf("trigger:   %s at %.2f s\n", event.c_str(), t);
                        observer.input(t, "trigger " + event + " (shortcut)");
                        rt.call(engine.world().level, "TriggerEvent",
                                {vm::Value::name(vm::intern(event)), vm::Value::object(engine.world().level), vm::Value::object(nullptr)});
                    }
                for (auto& [when, what] : gotos)
                    if (when >= 0 && t >= when) {
                        when = -1;
                        const std::string name = what.substr(0, what.find(','));
                        const std::string state = what.substr(what.find(',') + 1);
                        vm::Object* target = nullptr;
                        for (vm::Object* a : engine.world().actors)
                            if (iequals(vm::name_text(a->name), name)) target = a;
                        observer.input(t, "goto " + what + " (shortcut)");
                        std::printf("goto:      %s to %s at %.2f s%s\n", name.c_str(), state.c_str(), t, target ? "" : " (no such actor)");
                        if (target) rt.goto_state(target, vm::intern(state));
                    }
                for (const auto& lk : looks)
                    if (t >= lk.t0 && t < lk.t1) engine.mouse_look(lk.dx, lk.dy);
                for (Route& r : routes) {
                    if (t < r.t || r.next >= r.marks.size() || !pawn) continue;
                    // A route belongs to the level it started in.
                    if (r.level < 0) r.level = engine.level_serial();
                    if (r.level != engine.level_serial()) {
                        std::printf("route:     ends (the level changed) at %.2f s\n", t);
                        r.next = r.marks.size();
                        if (r.down) engine.key_event(87, 3), r.down = false;
                        continue;
                    }
                    vm::Object* target = nullptr;
                    for (vm::Object* a : engine.world().actors)
                        if (iequals(vm::name_text(a->name), r.marks[r.next])) target = a;
                    const vm::Value& at = target ? rt.prop(target, "Location") : rt.prop(pawn, "Location");
                    const vm::Value& me = rt.prop(pawn, "Location");
                    const auto view = engine.view();
                    if (at.elems.size() < 3 || me.elems.size() < 3 || !view.valid) continue;
                    const float dx = at.elems[0].as_float() - me.elems[0].as_float(), dy = at.elems[1].as_float() - me.elems[1].as_float();
                    const float dist = std::sqrt(dx * dx + dy * dy);
                    if (!target || dist < 64) {
                        std::printf("route:     %s %s at %.2f s\n", r.marks[r.next].c_str(), target ? "reached" : "(no such actor)", t);
                        ++r.next;
                        r.best = 1e9f;
                        r.since = t;
                        if (r.next >= r.marks.size() && r.down) engine.key_event(87, 3), r.down = false;
                        continue;
                    }
                    if (dist < r.best - 8) r.best = dist, r.since = t;
                    else if (t - r.since > 4) {
                        std::printf("route:     stuck %.0f units from %s at %.2f s\n", dist, r.marks[r.next].c_str(), t);
                        r.since = t;
                    }
                    float turn = std::atan2(dy, dx) - view.rotation[1];
                    while (turn > 3.14159265f) turn -= 6.2831853f;
                    while (turn < -3.14159265f) turn += 6.2831853f;
                    engine.mouse_look(std::clamp(turn * 57.29578f * 56 * 0.5f, -2000.0f, 2000.0f), 0);
                    if (!r.down) engine.key_event(87, 1), r.down = true;
                }
                {
                    // At most one reaction at a time: the first whose actor is in its state.
                    bool busy = false;
                    for (React& r : reacts) {
                        if (r.pressed >= 0) {
                            if (t >= r.until) {
                                engine.key_event(r.key, 3);
                                observer.input(t, "react release " + std::to_string(r.key));
                                r.pressed = -1;
                                r.until = t + 0.4f;  // a short pause before the next press
                            }
                            busy = true;
                            break;
                        }
                    }
                    for (React& r : reacts) {
                        if (busy || t < r.t0 || t >= r.t1 || t < r.until) continue;
                        // ACTOR is an actor's name, or a class: then the first actor of
                        // that class in STATE. TARGET "self" is that actor, "pawn" its Pawn.
                        vm::Object* who = nullptr;
                        vm::Object* target = nullptr;
                        auto in_state = [&](vm::Object* a) { return a->state && iequals(vm::name_text(a->state->name), r.state); };
                        for (vm::Object* a : engine.world().actors) {
                            if (iequals(vm::name_text(a->name), r.actor)) who = a;
                            else if (!who && a->cls && iequals(vm::name_text(a->cls->name), r.actor) && in_state(a)) who = a;
                            if (iequals(vm::name_text(a->name), r.target)) target = a;
                        }
                        if (who && iequals(r.target, "self")) target = who;
                        if (who && iequals(r.target, "pawn")) {
                            const vm::Value& p = rt.prop(who, "Pawn");
                            target = p.type == vm::ValueType::Object ? p.o : nullptr;
                        }
                        if (!who || !target || !in_state(who)) continue;
                        busy = true;
                        const auto view = engine.view();
                        const vm::Value& at = rt.prop(target, "Location");
                        if (!view.valid || at.elems.size() < 3) break;
                        const float dx = at.elems[0].as_float() - view.location[0], dy = at.elems[1].as_float() - view.location[1],
                                    dz = at.elems[2].as_float() - view.location[2];
                        auto wrap = [](float a) { while (a > 3.14159265f) a -= 6.2831853f; while (a < -3.14159265f) a += 6.2831853f; return a; };
                        const float dyaw = wrap(std::atan2(dy, dx) - view.rotation[1]) * 57.29578f;
                        const float dpitch = wrap(std::atan2(dz, std::sqrt(dx * dx + dy * dy)) - view.rotation[0]) * 57.29578f;
                        if (std::fabs(dyaw) > 0.05f || std::fabs(dpitch) > 0.05f)
                            engine.mouse_look(std::clamp(dyaw * 56 * 0.5f, -2000.0f, 2000.0f), std::clamp(-dpitch * 56 * 0.5f, -2000.0f, 2000.0f));
                        if (std::fabs(dyaw) < r.tolerance && std::fabs(dpitch) < r.tolerance) {
                            engine.key_event(r.key, 1);
                            observer.input(t, "react press " + std::to_string(r.key) + " at " + r.target);
                            r.pressed = t;
                            r.until = t + r.hold;
                        }
                        break;
                    }
                }
                for (const auto& [when, name] : aims) {
                    if (t < when || t >= when + 1.5f) continue;
                    const auto view = engine.view();
                    vm::Object* target = nullptr;
                    for (vm::Object* a : engine.world().actors)
                        if (iequals(vm::name_text(a->name), name)) target = a;
                    if (!view.valid || !target) continue;
                    const vm::Value& at = rt.prop(target, "Location");
                    if (at.elems.size() < 3) continue;
                    const float dx = at.elems[0].as_float() - view.location[0], dy = at.elems[1].as_float() - view.location[1],
                                dz = at.elems[2].as_float() - view.location[2];
                    const float yaw = std::atan2(dy, dx), pitch = std::atan2(dz, std::sqrt(dx * dx + dy * dy));
                    auto wrap = [](float r) { while (r > 3.14159265f) r -= 6.2831853f; while (r < -3.14159265f) r += 6.2831853f; return r; };
                    const float dyaw = wrap(yaw - view.rotation[1]) * 57.29578f, dpitch = wrap(pitch - view.rotation[0]) * 57.29578f;
                    const float px = std::clamp(dyaw * 56 * 0.5f, -2000.0f, 2000.0f), py = std::clamp(-dpitch * 56 * 0.5f, -2000.0f, 2000.0f);
                    if (std::fabs(dyaw) > 0.05f || std::fabs(dpitch) > 0.05f) engine.mouse_look(px, py);
                    if (t + dt >= when + 1.5f)
                        std::printf("aim:       %s off by yaw %.2f, pitch %.2f degrees at %.2f s\n", name.c_str(), dyaw, dpitch, t);
                }
                engine.tick(dt);
                if (blend_check)
                    for (const float bt : {0.0f, 0.25f, 0.5f, 0.75f}) engine.check_blend(bt, blend_totals);
                observer.tick(t + dt, engine, rt);
                if (sounds) {
                    // Each second: what is playing, how far away and how loud
                    // in each ear (no audio device here; the mixer still runs).
                    std::vector<float> scratch_audio(static_cast<std::size_t>(media::Mixer::kRate / 30) * 2);
                    engine.mixer().render(scratch_audio.data(), scratch_audio.size() / 2);
                    if (std::floor(t + dt) != std::floor(t)) {
                        const auto st = engine.sound().stats();
                        const auto v = engine.view();
                        std::printf("sounds:    t=%.0f s: %d effects, %d ambient, %d music; listener %.0f,%.0f,%.0f yaw %.0f\n",
                                    t + dt, st.effects, st.ambients, st.music, v.location[0], v.location[1], v.location[2],
                                    v.rotation[1] * 57.2958f);
                        std::fputs(engine.sound().describe().c_str(), stdout);
                    }
                }
                if (track && pawn && static_cast<int>((t + dt) * 2) != static_cast<int>(t * 2)) {
                    const vm::Value& l = rt.prop(pawn, "Location");
                    const vm::Object* state = pawn->state ? pawn : nullptr;
                    const auto v = engine.view();
                    std::printf("track:     %.1f s %s at (%.0f %.0f %.0f) state %s; view yaw %.0f pitch %.0f\n", t + dt,
                                rt.describe(vm::Value::object(pawn)).c_str(),
                                l.elems.size() > 2 ? l.elems[0].as_float() : 0.0f, l.elems.size() > 2 ? l.elems[1].as_float() : 0.0f,
                                l.elems.size() > 2 ? l.elems[2].as_float() : 0.0f,
                                state ? vm::name_text(pawn->state->name).c_str() : "None", v.rotation[1] * 57.2958f,
                                v.rotation[0] * 57.2958f);
                    const vm::Value& pr = rt.prop(pawn, "Rotation");
                    if (pr.elems.size() > 1) std::printf("           facing yaw %.0f\n", static_cast<float>(pr.elems[1].as_int() & 0xFFFF) * 360.0f / 65536.0f);
                }
                for (auto& [when, file] : shots_at)
                    if (when >= 0 && t + dt > when) {
                        when = -1;
                        vm::DrawList shot_frame;
                        engine.draw(w, h, shot_frame);
                        vm::SoftwareCanvas soft(rt);
                        const bool ok = write_png(path_from_utf8(file), soft.draw(shot_frame), w, h);
                        vm::Object* page = engine.gui().controller ? rt.prop(engine.gui().controller, "ActivePage").o : nullptr;
                        std::printf("shot:      %s at %.2f s%s; menu %s\n", file.c_str(), t + dt, ok ? "" : " (cannot write)",
                                    page ? page->cls->path.c_str() : "none");
                        if (menu_tree && engine.gui().controller) {
                            std::printf("  menu stack:");
                            for (const vm::Value& v : rt.prop(engine.gui().controller, "MenuStack").elems)
                                std::printf(" %s", v.o ? v.o->cls->path.c_str() : "None");
                            std::printf("\n");
                        }
                        if (menu_tree && page) std::fputs(engine.gui().describe(page).c_str(), stdout);
                    }
                if (engine.quit_requested()) break;
            }
            for (auto [x, y] : mouse) engine.mouse_move(x, y);
            {
                // The game draws every frame and some HUD items size themselves from the
                // previous frame's canvas scale, so draw once before the frame we keep.
                vm::DrawList warmup;
                engine.draw(w, h, warmup);
            }
            engine.draw(w, h, frame);
            observer.texts(observe_t, frame);
            if (!dump.empty())
                for (vm::Object* a : engine.world().actors)
                    if (a->cls && (dump == "*" || iequals(vm::name_text(a->cls->name), dump))) dump_object(rt, a, 0);
            if (actors) {
                // What `lapifors run` draws for actors with a skeletal mesh:
                // each mesh once, with its size, to check it loads and scales.
                std::map<vm::Object*, std::size_t> users;
                for (vm::Object* a : engine.world().actors)
                    if (!rt.prop(a, "bDeleteMe").as_bool() && rt.prop(a, "DrawType").as_int() == 2)
                        if (vm::Object* m = rt.prop(a, "Mesh").o) ++users[m];
                for (const auto& [m, count] : users) {
                    std::string error;
                    auto am = m->source ? scene::build_actor_mesh(rt.packages(), m->source, error) : std::nullopt;
                    if (!am) {
                        std::printf("actor mesh %s (%zu actors): %s\n", rt.describe(vm::Value::object(m)).c_str(), count,
                                    m->source ? error.c_str() : "not from a package");
                        continue;
                    }
                    std::size_t tris = 0, textured = 0;
                    std::array<float, 6> b{1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f};
                    for (const auto& part : am->meshes) {
                        tris += part.indices.size() / 3;
                        if (part.texture >= 0) ++textured;
                        for (const auto& v : part.vertices) {
                            const auto p = render::transform_point(am->local, {v.position[0], v.position[1], v.position[2]});
                            for (int k = 0; k < 3; ++k) {
                                b[k] = std::min(b[k], p[k]);
                                b[3 + k] = std::max(b[3 + k], p[k]);
                            }
                        }
                    }
                    std::printf("actor mesh %s (%zu actors): %zu triangles, %zu/%zu parts textured, size %.0f x %.0f x %.0f, z %.0f..%.0f\n",
                                rt.describe(vm::Value::object(m)).c_str(), count, tris, textured, am->meshes.size(),
                                b[3] - b[0], b[4] - b[1], b[5] - b[2], b[2], b[5]);
                }
                // Each actor's parts: the material each draws with, and
                // whether it comes from the actor's Skins or the mesh.
                for (vm::Object* a : engine.world().actors) {
                    if (rt.prop(a, "bDeleteMe").as_bool() || rt.prop(a, "DrawType").as_int() != 2) continue;
                    vm::Object* m = rt.prop(a, "Mesh").o;
                    if (!m || !m->source) continue;
                    std::string error;
                    auto am = scene::build_actor_mesh(rt.packages(), m->source, error);
                    if (!am) continue;
                    const auto v3 = [&](const char* name) {
                        const vm::Value& v = rt.prop(a, name);
                        std::array<float, 3> out{};
                        for (std::size_t i = 0; i < 3 && i < v.elems.size(); ++i) out[i] = v.elems[i].as_float();
                        return out;
                    };
                    const auto loc = v3("Location"), pivot = v3("PrePivot");
                    float low = 1e30f;
                    const render::Mat4 placed = actor_mesh_transform(rt, a, *am);
                    for (const auto& part : am->meshes)
                        for (const auto& vx : part.vertices)
                            low = std::min(low, render::transform_point(placed, {vx.position[0], vx.position[1], vx.position[2]})[2]);
                    std::printf("actor %s%s: at z %.1f, collision height %.1f, PrePivot %.1f %.1f %.1f, mesh bottom (reference pose) z %.1f, mesh offset z %.1f, box bottom %.1f\n",
                                rt.describe(vm::Value::object(a)).c_str(), rt.prop(a, "bHidden").as_bool() ? " (hidden)" : "", loc[2],
                                rt.prop(a, "CollisionHeight").as_float(), pivot[0], pivot[1], pivot[2], low, am->local.m[14], am->box_bottom);
                    for (std::size_t p = 0; p < am->meshes.size(); ++p) {
                        const unreal::ObjectHandle src = actor_part_material(rt, a, *am, p);
                        const bool from_skin = src && (am->slots[p] >= am->slot_materials.size() ||
                                                       src.pkg != am->slot_materials[am->slots[p]].pkg ||
                                                       src.ref != am->slot_materials[am->slots[p]].ref);
                        std::string merr;
                        auto mat = src ? scene::load_actor_material(rt.packages(), src, am->poly_flags[p], merr) : std::nullopt;
                        std::printf("  part %zu: slot %zu flags 0x%x, %zu tris: %s%s%s\n", p, am->slots[p], am->poly_flags[p],
                                    am->meshes[p].indices.size() / 3, src ? src.pkg->object_path(src.ref).c_str() : "(no material)",
                                    from_skin ? " (Skins)" : "",
                                    mat ? (" -> " + mat->name + " " + std::to_string(mat->image.width) + "x" + std::to_string(mat->image.height) +
                                           " blend " + std::to_string(static_cast<int>(mat->blend))).c_str()
                                        : (src ? (" FAILED: " + merr).c_str() : ""));
                    }
                }
                // Actors the game is animating: how far posing moves their
                // vertices from the reference pose (0 would mean no effect).
                for (const auto& [a, anim] : engine.world().anims) {
                    vm::Object* m = rt.prop(a, "Mesh").o;
                    if (!m || !m->source || !anim.sequence) continue;
                    std::string error;
                    auto model = scene::build_actor_model(rt.packages(), m->source, error);
                    std::vector<std::vector<render::Vertex>> parts;
                    if (!model || !scene::pose_actor_model(*model, vm::name_text(anim.sequence), anim.frame, parts)) {
                        std::printf("posed %s: %s %.2f: cannot pose\n", rt.describe(vm::Value::object(a)).c_str(),
                                    vm::name_text(anim.sequence).c_str(), anim.frame);
                        continue;
                    }
                    float moved = 0, posed_low = 1e30f, posed_high = -1e30f;
                    const render::Mat4 placed = actor_mesh_transform(rt, a, model->drawable);
                    for (std::size_t p = 0; p < parts.size(); ++p)
                        for (std::size_t v = 0; v < parts[p].size(); ++v) {
                            const auto& pp = parts[p][v].position;
                            { const float z = render::transform_point(placed, {pp[0], pp[1], pp[2]})[2]; posed_low = std::min(posed_low, z); posed_high = std::max(posed_high, z); }
                            const auto& ref = model->drawable.meshes[p].vertices[v].position;
                            float d2 = 0;
                            for (int k = 0; k < 3; ++k) d2 += (parts[p][v].position[k] - ref[k]) * (parts[p][v].position[k] - ref[k]);
                            moved = std::max(moved, std::sqrt(d2));
                        }
                    std::printf("posed %s: %s at %.2f%s, vertices move up to %.0f units, lowest point z %.1f, highest %.1f (collision bottom %.1f)\n",
                                rt.describe(vm::Value::object(a)).c_str(), vm::name_text(anim.sequence).c_str(), anim.frame,
                                anim.looping ? " (loop)" : "", moved, posed_low, posed_high,
                                (rt.prop(a, "Location").elems.size() > 2 ? rt.prop(a, "Location").elems[2].as_float() : 0.0f) -
                                    rt.prop(a, "CollisionHeight").as_float());
                    if (const vm::Value& l = rt.prop(a, "Location"); l.elems.size() > 2) {
                        const unreal::Vec3 from{l.elems[0].as_float(), l.elems[1].as_float(), l.elems[2].as_float()};
                        if (auto hit = engine.world().trace(from, {from[0], from[1], from[2] - 400}))
                            std::printf("    floor below at z %.1f\n", hit->location[2]);
                    }
                    const auto layers = actor_anim_layers(engine.world(), a);
                    for (std::size_t li = 1; li < layers.size(); ++li)
                        std::printf("    channel layer: %s at %.2f, weight %.2f, from bone %s\n", layers[li].sequence.c_str(), layers[li].frame,
                                    layers[li].alpha, layers[li].bone.empty() ? "(all)" : layers[li].bone.c_str());
                }
            }
            if (const auto v = engine.view(); v.valid)
                std::printf("view:      at %.0f %.0f %.0f, pitch %.1f yaw %.1f roll %.1f degrees, fov %.0f\n", v.location[0],
                            v.location[1], v.location[2], v.rotation[0] * 57.2958f, v.rotation[1] * 57.2958f,
                            v.rotation[2] * 57.2958f, v.fov);
            vm::Object* page = engine.gui().controller ? rt.prop(engine.gui().controller, "ActivePage").o : nullptr;
            if (blend_check)
                std::printf("blend:     %ld actors drawn between ticks, %ld outside their tick's span, %ld values not restored\n",
                            blend_totals.blended, blend_totals.outside, blend_totals.not_restored);
            std::printf("ran:       %.1f seconds; map %s; menu %s; %zu things drawn\n", rt.time,
                        engine.world().map_name.c_str(), page ? page->cls->path.c_str() : "none", frame.items.size());
            if (engine.world().particles)
                std::printf("particles: %zu alive\n", engine.world().particles->live_particles());
            if (list)
                for (const auto& it : frame.items)
                    std::printf("  %-40s %6.1f %6.1f %6.1f %6.1f  uv %g,%g %gx%g  rgba %d,%d,%d,%d style %d\n",
                                rt.describe(vm::Value::object(it.material)).c_str(), it.x, it.y, it.w, it.h, it.u, it.v, it.ul,
                                it.vl, it.color[0], it.color[1], it.color[2], it.color[3], it.style);
            if (!world_shot.empty()) {
                std::string error;
                if (!save_world_shot(rt, engine, world_shot, w, h, "", 0, error)) {
                    std::fprintf(stderr, "lapifors vm: world shot: %s\n", error.c_str());
                    return 1;
                }
                // One more picture per --look-at, named FILE-ACTOR.png.
                for (const auto& [name, distance] : look_ats) {
                    std::string file = world_shot;
                    if (file.size() > 4 && iequals(std::string_view(file).substr(file.size() - 4), ".png")) file.resize(file.size() - 4);
                    file += "-" + name + ".png";
                    if (!save_world_shot(rt, engine, file, w, h, name, distance, error))
                        std::fprintf(stderr, "lapifors vm: world shot of %s: %s\n", name.c_str(), error.c_str());
                }
            }
            if (!shot.empty()) {
                vm::SoftwareCanvas soft(rt);
                if (!write_png(path_from_utf8(shot), soft.draw(frame), w, h)) {
                    std::fprintf(stderr, "lapifors vm: cannot write %s\n", shot.c_str());
                    return 1;
                }
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
            return 1;
        }
        const auto missing = rt.missing_natives();
        std::printf("missing natives: %zu\n", missing.size());
        for (std::size_t i = 0; i < missing.size() && i < 40; ++i)
            std::printf("  %6zu  %s\n", missing[i].second, missing[i].first.c_str());
        return 0;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--defaults") {
        try {
            vm::Class* cls = rt.find_class(args[2]);
            if (!cls || !cls->defaults) {
                // An object in a package (a menu's button, a style...): what it sets.
                if (vm::Object* o = rt.load_object(args[2], nullptr)) {
                    dump_object(rt, o, 0);
                    return 0;
                }
                std::fprintf(stderr, "lapifors vm: no class or object %s\n", args[2]);
                return 1;
            }
            // Everything, not just what differs from the super class.
            for (const vm::Property* p : cls->properties)
                for (int i = 0; i < p->array_dim; ++i) {
                    std::string name = vm::name_text(p->name);
                    if (p->array_dim > 1) name += "[" + std::to_string(i) + "]";
                    std::printf("%s = %s\n", name.c_str(),
                                rt.describe(cls->defaults->props[static_cast<std::size_t>(p->slot + i)]).substr(0, 400).c_str());
                }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
            return 1;
        }
        return 0;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--layout") {
        // Where each property sits in the original's C++ object, by UE2's
        // packing (bools share a 32-bit word, bytes pack, the rest align
        // to 4): for reading the original game's native code.
        vm::Class* cls = rt.find_class(args[2]);
        if (!cls) {
            std::fprintf(stderr, "lapifors vm: no class %s\n", args[2]);
            return 1;
        }
        struct Layout {
            static int size_of(const vm::Property& p) {
                switch (p.kind) {
                    case vm::PropKind::Byte: return 1;
                    case vm::PropKind::String: case vm::PropKind::Array: return 12;
                    case vm::PropKind::Delegate: return 8;
                    case vm::PropKind::Struct: return p.struct_type ? walk(*p.struct_type, nullptr) : 4;
                    default: return 4;
                }
            }
            static int walk(const vm::Struct& st, const std::function<void(const vm::Property&, int, int)>* print) {
                int offset = 0, bit = 32;
                for (const vm::Property* p : st.properties) {
                    if (p->kind == vm::PropKind::Bool) {
                        if (bit >= 32) {
                            offset = (offset + 3) & ~3;
                            bit = 0;
                            offset += 4;
                        }
                        if (print) (*print)(*p, offset - 4, bit);
                        ++bit;
                        continue;
                    }
                    bit = 32;
                    const int size = size_of(*p);
                    if (size != 1) offset = (offset + 3) & ~3;
                    if (print) (*print)(*p, offset, -1);
                    offset += size * p->array_dim;
                }
                return (offset + 3) & ~3;
            }
        };
        const std::function<void(const vm::Property&, int, int)> print = [](const vm::Property& p, int offset, int bit) {
            if (bit >= 0) std::printf("0x%04x bit %2d (0x%08x)  %s\n", offset, bit, 1u << bit, vm::name_text(p.name).c_str());
            else std::printf("0x%04x                    %s%s\n", offset, vm::name_text(p.name).c_str(),
                             p.array_dim > 1 ? ("[" + std::to_string(p.array_dim) + "]").c_str() : "");
        };
        std::printf("size 0x%x\n", Layout::walk(*cls, &print));
        return 0;
    }
    if (args.size() >= 3 && std::string_view(args[1]) == "--decompile") {
        const std::string target = args[2];
        try {
            if (target.find('.') == std::string::npos) {
                // A whole package: every class in it.
                const unreal::Package* pkg = rt.packages().get(target);
                if (!pkg) {
                    std::fprintf(stderr, "lapifors vm: no package %s\n", target.c_str());
                    return 1;
                }
                for (std::size_t i = 0; i < pkg->exports().size(); ++i) {
                    if (pkg->exports()[i].class_ref != 0) continue;
                    const std::string name = pkg->object_name(static_cast<unreal::ObjectRef>(i + 1));
                    if (vm::Class* cls = rt.find_class(target, name))
                        std::fputs((vm::decompile_class(rt, *cls) + "\n").c_str(), stdout);
                }
                return 0;
            }
            if (vm::Class* cls = rt.find_class(target)) {
                std::fputs(vm::decompile_class(rt, *cls).c_str(), stdout);
                return 0;
            }
            const auto last = target.rfind('.');
            if (last == std::string::npos) return usage();
            vm::Class* cls = rt.find_class(target.substr(0, last));
            if (!cls) {
                std::fprintf(stderr, "lapifors vm: no class %s\n", target.substr(0, last).c_str());
                return 1;
            }
            const vm::NameId name = vm::intern(target.substr(last + 1));
            if (vm::State* st = cls->find_state(name)) {
                std::fputs(vm::decompile(rt, *st).c_str(), stdout);
                for (const auto& [n, f] : st->functions) std::fputs(("\n" + vm::decompile(rt, *f)).c_str(), stdout);
                return 0;
            }
            if (vm::Function* fn = cls->find_function(name)) {
                std::fputs(vm::decompile(rt, *fn).c_str(), stdout);
                return 0;
            }
            std::fprintf(stderr, "lapifors vm: %s not found\n", target.c_str());
        } catch (const std::exception& e) {
            std::fprintf(stderr, "lapifors vm: %s\n", e.what());
        }
        return 1;
    }
    return usage();
}

}  // namespace lapifors
