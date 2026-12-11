// `lapifors run`: the game in a window. The engine runs the game's own scripts;
// this file owns the window, input, sound and drawing of the engine's 2D layer
// (menus, HUD, movies) on the GPU.

#include "app/commands.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <SDL3/SDL.h>

#include "app/fire_uploads.h"
#include "app/gamepad.h"
#include "app/particle_draw.h"
#include "vm/fluid.h"
#include "app/material_switches.h"
#include "app/scene_gpu.h"
#include "media/movie.h"
#include "platform/paths.h"
#include "platform/png.h"
#include "platform/text.h"
#include "app/actor_draw.h"
#include "launcher/window_icon.h"
#include "render/renderer.h"
#include "scene/actor_mesh.h"
#include "scene/level_scene.h"
#include "scene/static_mesh_parts.h"
#include "unreal/material.h"
#include "vm/canvas.h"
#include "vm/game_engine.h"
#include "vm/gui.h"
#include "vm/natives.h"
#include "vm/raster.h"
#include "vm/runtime.h"
#include "vm/world.h"

namespace lapifors {

namespace {

// The game logic's tick: the original ran with vsync at 60 Hz, so its world
// moved in steps of a sixtieth of a second.
constexpr double kTick = 1.0 / 60.0;


namespace fs = std::filesystem;
constexpr int kNoGpu = 3;  // exit code when no GPU can be used (tests skip on it)

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors run [system folder] [--map MAP.unr] [--size WxH]\n"
                 "                    [--seconds S --screenshot FILE] [--debug-console]\n"
                 "                    [--show-collision] [--dev-tools]\n"
                 "                    [--fullscreen | --windowed] [--fps N] [--no-vsync]\n"
                 "       lapifors run --test FILE\n"
                 "\n"
                 "Runs the game in a window, starting from the game's first map (the intro\n"
                 "and main menu) or from --map. Without a system folder it plays the game\n"
                 "that 'lapifors import' put in the per-user data folder. --size sets the\n"
                 "game's resolution (default: the game's windowed resolution). With\n"
                 "--screenshot it runs S seconds\n"
                 "without a window and saves the last frame. --debug-console turns on the\n"
                 "game's own developer console (Tab) in memory; no game file is changed.\n"
                 "--show-collision draws characters and triggers as plain cylinders (their\n"
                 "collision shapes): green the player, orange others, blue rings triggers.\n"
                 "--dev-tools lets F1 (or `) open Lapifors' developer tools menu: go to any\n"
                 "level, teleport, skip a cutscene, god mode, noclip, game speed, collision\n"
                 "shapes, frame rate and position. The game holds still while it is open.\n"
                 "--fullscreen or --windowed starts that way whatever the game's options say.\n"
                 "--fps N draws at most N frames a second (0: no limit) and --no-vsync shows\n"
                 "frames without waiting for the display; the game logic still ticks 60 times\n"
                 "a second, and frames in between are drawn part way between ticks.\n"
                 "--test draws a made-up 2D layer (every blend style, a movie-style image)\n"
                 "on the GPU without a window, checks it against the CPU drawing of the\n"
                 "same layer, and saves it.\n");
    return 2;
}

// Draws a vm::DrawList with the renderer's 2D layer, keeping a GPU texture
// for each material and movie it has seen.
class DrawListRenderer {
public:
    DrawListRenderer(vm::Runtime& rt, render::Renderer& r) : rt_(rt), r_(r) {}

    void draw(const vm::DrawList& list) {
        fire_.refresh(r_);
        r_.set_2d_size(static_cast<float>(list.width), static_cast<float>(list.height));
        for (const vm::DrawItem& it : list.items) {
            if (it.w <= 0 || it.h <= 0 || it.style == vm::kStyleNone) continue;
            render::TextureId tex = r_.white_texture();
            bool masked = false, alpha = false;
            float tw = 1, th = 1;
            if (it.image) {
                tex = movie_texture(it);
                tw = static_cast<float>(it.image->width), th = static_cast<float>(it.image->height);
            } else if (it.material) {
                const Texture& t = texture(it.material);
                tex = t.id;
                masked = t.masked;
                alpha = t.alpha;
                tw = t.width, th = t.height;
            }
            render::Blend blend = render::Blend::Opaque;
            switch (it.style) {
                case vm::kStyleMasked: blend = render::Blend::Masked; break;
                case vm::kStyleTranslucent: blend = render::Blend::Translucent; break;
                case vm::kStyleModulated: blend = render::Blend::Modulated; break;
                case vm::kStyleAlpha: case vm::kStyleParticle: case vm::kStyleAlphaZ: blend = render::Blend::Alpha; break;
                case vm::kStyleAdditive: blend = render::Blend::Additive; break;
                // A texture with bAlphaTexture blends by its alpha even when drawn plainly.
                default: blend = alpha ? render::Blend::Alpha : masked ? render::Blend::Masked : render::Blend::Opaque; break;
            }
            const float u0 = it.u / tw, v0 = it.v / th, u1 = (it.u + it.ul) / tw, v1 = (it.v + it.vl) / th;
            const float x0 = it.x, y0 = it.y, x1 = it.x + it.w, y1 = it.y + it.h;
            auto vtx = [&](float x, float y, float u, float v) {
                return render::Vertex2D{{x, y}, {u, v}, {it.color[0], it.color[1], it.color[2], it.color[3]}};
            };
            const render::Vertex2D quad[6] = {vtx(x0, y0, u0, v0), vtx(x1, y0, u1, v0), vtx(x1, y1, u1, v1),
                                              vtx(x0, y0, u0, v0), vtx(x1, y1, u1, v1), vtx(x0, y1, u0, v1)};
            r_.draw_2d(quad, tex, blend);
        }
    }

private:
    FireUploads fire_;  // HUD textures that are fire textures
    struct Texture {
        render::TextureId id = 0;
        bool masked = false;
        bool alpha = false;
        float width = 1, height = 1;  // in the units the scripts use (USize, VSize)
    };

    const Texture& texture(vm::Object* material) {
        auto it = textures_.find(material);
        if (it != textures_.end()) return it->second;
        Texture t;
        t.id = r_.white_texture();
        if (material->source) {
            std::string error;
            if (auto m = unreal::resolve_material(rt_.packages(), *material->source.pkg, material->source.ref, error)) {
                if (auto img = unreal::load_texture(rt_.packages(), *m, error)) {
                    t.id = r_.add_texture(img->rgba, img->width, img->height);
                    fire_.add(*img, t.id);
                    t.masked = img->masked;
                    t.alpha = img->alpha;
                    t.width = static_cast<float>(img->width), t.height = static_cast<float>(img->height);
                }
            }
            if (!error.empty() && rt_.log) rt_.log("texture " + vm::name_text(material->name) + ": " + error);
        }
        if (rt_.canvas) {
            // UVs are in the texture's script size, which can differ from the mip decoded.
            const auto size = rt_.canvas->texture_size(material);
            if (size[0] > 0 && size[1] > 0) t.width = size[0], t.height = size[1];
        }
        return textures_.emplace(material, t).first->second;
    }

    render::TextureId movie_texture(const vm::DrawItem& it) {
        auto& m = movies_[it.image];
        if (!m.made || m.width != it.image->width || m.height != it.image->height) {
            m.id = r_.add_texture(it.image->rgba, it.image->width, it.image->height, false);
            m.made = true;
            m.width = it.image->width, m.height = it.image->height;
            m.version = it.image_version;
        } else if (m.version != it.image_version) {
            r_.update_texture(m.id, it.image->rgba, m.width, m.height);
            m.version = it.image_version;
        }
        return m.id;
    }

    struct MovieTexture {
        render::TextureId id = 0;
        bool made = false;
        int width = 0, height = 0;
        std::uint64_t version = 0;
    };

    vm::Runtime& rt_;
    render::Renderer& r_;
    std::map<vm::Object*, Texture> textures_;
    std::map<const unreal::RgbaImage*, MovieTexture> movies_;
};

// Unreal's key codes (EInputKey) for SDL's keys.
int unreal_key(SDL_Keycode k) {
    if (k >= SDLK_A && k <= SDLK_Z) return 'A' + static_cast<int>(k - SDLK_A);
    if (k >= SDLK_0 && k <= SDLK_9) return '0' + static_cast<int>(k - SDLK_0);
    if (k >= SDLK_F1 && k <= SDLK_F12) return 0x70 + static_cast<int>(k - SDLK_F1);
    switch (k) {
        case SDLK_BACKSPACE: return 0x08;
        case SDLK_TAB: return 0x09;
        case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0D;
        case SDLK_LSHIFT: case SDLK_RSHIFT: return 0x10;
        case SDLK_LCTRL: case SDLK_RCTRL: return 0x11;
        case SDLK_LALT: case SDLK_RALT: return 0x12;
        case SDLK_PAUSE: return 0x13;
        case SDLK_CAPSLOCK: return 0x14;
        case SDLK_ESCAPE: return 0x1B;
        case SDLK_SPACE: return 0x20;
        case SDLK_PAGEUP: return 0x21;
        case SDLK_PAGEDOWN: return 0x22;
        case SDLK_END: return 0x23;
        case SDLK_HOME: return 0x24;
        case SDLK_LEFT: return 0x25;
        case SDLK_UP: return 0x26;
        case SDLK_RIGHT: return 0x27;
        case SDLK_DOWN: return 0x28;
        case SDLK_INSERT: return 0x2D;
        case SDLK_DELETE: return 0x2E;
        case SDLK_GRAVE: return 0xC0;
        case SDLK_MINUS: return 0xBD;
        case SDLK_EQUALS: return 0xBB;
        case SDLK_COMMA: return 0xBC;
        case SDLK_PERIOD: return 0xBE;
        case SDLK_SLASH: return 0xBF;
        case SDLK_SEMICOLON: return 0xBA;
        case SDLK_APOSTROPHE: return 0xDE;
        case SDLK_LEFTBRACKET: return 0xDB;
        case SDLK_RIGHTBRACKET: return 0xDD;
        case SDLK_BACKSLASH: return 0xDC;
        default: return 0;
    }
}

constexpr int kPress = 1, kRelease = 3;
constexpr int kLeftMouse = 0x01, kRightMouse = 0x02, kMiddleMouse = 0x04, kWheelUp = 0xEC, kWheelDown = 0xED;

// Plays the engine's mixer on the default output device: SDL asks for more
// samples on its audio thread and the mixer renders them.
class SoundOut {
public:
    explicit SoundOut(media::Mixer& mixer) : mixer_(mixer) {
        if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return;
        const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, media::Mixer::kRate};
        stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &SoundOut::feed, this);
        if (stream_) SDL_ResumeAudioStreamDevice(stream_);
    }
    ~SoundOut() {
        if (stream_) SDL_DestroyAudioStream(stream_);
    }
    SoundOut(const SoundOut&) = delete;
    SoundOut& operator=(const SoundOut&) = delete;

private:
    static void SDLCALL feed(void* self, SDL_AudioStream* stream, int additional, int) {
        auto& out = *static_cast<SoundOut*>(self);
        const std::size_t frames = static_cast<std::size_t>(std::max(additional, 0)) / (2 * sizeof(float));
        if (frames == 0) return;
        out.buffer_.resize(frames * 2);
        out.mixer_.render(out.buffer_.data(), frames);
        SDL_PutAudioStreamData(stream, out.buffer_.data(), static_cast<int>(frames * 2 * sizeof(float)));
    }
    media::Mixer& mixer_;
    SDL_AudioStream* stream_ = nullptr;
    std::vector<float> buffer_;
};

// The level's static geometry on the GPU, rebuilt when the game travels.
class LevelView {
public:
    explicit LevelView(render::Renderer& r) : r_(r) {}

    // Queues the level as the player sees it; returns its view-projection.
    render::Mat4 queue(vm::GameEngine& engine, int width, int height) {
        fire_.refresh(r_);
        if (engine.level_serial() != serial_ && engine.map_path() == loaded_) {
            // The same map again (a saved game of it): new objects, same geometry.
            serial_ = engine.level_serial();
            models_.clear();
            actors_.clear();
            materials_.clear();
            movie_players_.clear();
            movers_.clear();
            movers_found_ = false;
            lumos_now_.clear();
            lumos_meshes_.clear();
            lumos_actor_meshes_.clear();
            for (const auto& [o, pm] : particle_meshes_)
                if (pm.capacity > 0) spare_particle_meshes_.emplace(pm.capacity, pm.mesh);
            particle_meshes_.clear();
            particle_textures_.clear();
            particle_mesh_parts_.clear();
            static_mesh_parts_.clear();
            fluid_meshes_.clear();
        }
        if (engine.map_path() != loaded_) {
            serial_ = engine.level_serial();
            loaded_ = engine.map_path();
            models_.clear();  // the old level's objects are gone
            actors_.clear();
            materials_.clear();
            movie_players_.clear();
            movers_.clear();
            movers_found_ = false;
            lumos_now_.clear();
            lumos_meshes_.clear();
            lumos_actor_meshes_.clear();
            for (const auto& [o, pm] : particle_meshes_)
                if (pm.capacity > 0) spare_particle_meshes_.emplace(pm.capacity, pm.mesh);
            particle_meshes_.clear();
            particle_textures_.clear();
            particle_mesh_parts_.clear();
            static_mesh_parts_.clear();
            fluid_meshes_.clear();
            fire_.clear();
            std::string error;
            scene_ = scene::build_level_scene(loaded_, error);
            material_switches_.clear();
            if (scene_) {
                uploaded_ = upload_scene(r_, *scene_);
                for (std::size_t i = 0; i < scene_->textures.size() && i < uploaded_.textures.size(); ++i)
                    fire_.add(scene_->textures[i].image, uploaded_.textures[i]);
                material_switches_ = find_material_switches(engine.world().rt, *scene_);
            }
            else std::fprintf(stderr, "lapifors run: cannot draw %s: %s\n", path_to_utf8(loaded_).c_str(), error.c_str());
        }
        const auto v = engine.view();
        if (!scene_ || !v.valid || engine.world_hidden()) return render::Mat4{};
        place_movers(engine.world());
        update_material_switches(engine.world().rt, *scene_, material_switches_);
        pan_scene_textures(r_, *scene_, uploaded_, engine.world().rt.time);
        queue_scene(r_, *scene_, uploaded_);
        queue_lumos();
        {
            const float aspect = height > 0 ? static_cast<float>(width) / static_cast<float>(height) : 1.0f;
            set_frustum(render::multiply(render::perspective(render::unreal_fov_y(v.fov, aspect), aspect, 4.0f, 65536.0f),
                                         render::unreal_view(v.location, v.rotation[1], v.rotation[0])));
        }
        queue_actors(engine.world());
        play_movie_textures(engine.world().rt.time);
        set_scene_fog(r_, *scene_, v.location);
        const float aspect = height > 0 ? static_cast<float>(width) / static_cast<float>(height) : 1.0f;
        // Unreal's field of view is horizontal (at 4:3; see unreal_fov_y).
        const float fov_y = render::unreal_fov_y(v.fov, aspect);
        queue_fluids(engine.world());
        queue_particles(engine.world(), v.location, v.rotation[1], v.rotation[0]);
        const render::Mat4 projection = render::perspective(fov_y, aspect, 4.0f, 65536.0f);
        queue_sky(r_, *scene_, uploaded_, projection, v.location, v.rotation[1], v.rotation[0]);
        return render::multiply(projection, render::unreal_view(v.location, v.rotation[1], v.rotation[0]));
    }

    // Draws characters and triggers as plain collision cylinders (a testing
    // aid: green for the player, orange for other characters, blue rings for
    // triggers). Each has a nose pointing the way it faces.
    void queue_debug_shapes(vm::GameEngine& engine) {
        if (!have_cylinders_) {
            have_cylinders_ = true;
            const std::array<std::array<std::uint8_t, 4>, 3> colours{{{60, 220, 90, 255}, {240, 150, 40, 255}, {70, 150, 255, 255}}};
            for (std::size_t i = 0; i < 3; ++i) cylinders_[i] = cylinder_mesh(colours[i], i < 2);
        }
        for (const auto& d : engine.debug_shapes()) {
            const auto kind = static_cast<std::size_t>(d.kind);
            if (d.kind == vm::GameEngine::DebugShape::Trigger) {
                // Rings at the bottom and top of the trigger's cylinder.
                for (float z : {-d.height, d.height}) {
                    const std::array<float, 3> at{d.location[0], d.location[1], d.location[2] + z};
                    r_.draw(cylinders_[kind], r_.white_texture(), render::unreal_transform(at, {0, d.yaw, 0}, {d.radius, d.radius, 1.5f}));
                }
            } else {
                r_.draw(cylinders_[kind], r_.white_texture(),
                        render::unreal_transform(d.location, {0, d.yaw, 0}, {d.radius, d.radius, d.height}));
            }
        }
    }

private:
    // Each emitter's particles as camera-facing quads, in a mesh of its own
    // refilled every frame.
    void queue_particles(vm::World& world, const std::array<float, 3>& eye, float yaw, float pitch) {
        if (!world.particles) return;
        std::array<float, 3> right{}, up{};
        vm::camera_axes(yaw, pitch, right, up);
        for (const auto& d : world.particles->draws()) {
            if (d.particles.empty() || d.capacity <= 0) continue;
            if (d.static_mesh) {
                for (const auto& part : particle_mesh_parts(world, d.static_mesh))
                    for (const auto& p : d.particles) r_.draw(part.mesh, part.texture, mesh_particle_transform(d, p), part.blend);
                continue;
            }
            auto tex = particle_textures_.find({d.texture, d.blend});
            if (tex == particle_textures_.end()) {
                std::string error;
                const auto m = particle_texture(world.rt.packages(), d, error);
                const render::TextureId id = m ? r_.add_texture(m->image.rgba, m->image.width, m->image.height) : r_.white_texture();
                if (m) fire_.add(m->image, id);
                tex = particle_textures_.emplace(std::make_pair(d.texture, d.blend), id).first;
            }
            auto& pm = particle_meshes_[d.emitter];
            if (pm.capacity != d.capacity) {
                // Meshes of emitters that are gone are used again (spells make new ones all the time).
                if (pm.capacity > 0) spare_particle_meshes_.emplace(pm.capacity, pm.mesh);
                pm.capacity = d.capacity;
                pm.indices.clear();
                vm::particle_quads(d, eye, right, up, particle_vertices_, pm.indices);
                if (auto spare = spare_particle_meshes_.find(d.capacity); spare != spare_particle_meshes_.end()) {
                    pm.mesh = spare->second;
                    spare_particle_meshes_.erase(spare);
                    r_.update_mesh(pm.mesh, particle_vertices_);
                } else {
                    pm.mesh = r_.add_mesh(particle_vertices_, pm.indices);
                }
            } else {
                vm::particle_quads(d, eye, right, up, particle_vertices_, pm.indices);
                r_.update_mesh(pm.mesh, particle_vertices_);
            }
            pm.seen = frame_;
            r_.draw(pm.mesh, tex->second, render::Mat4{}, d.blend);
        }
        for (auto it = particle_meshes_.begin(); it != particle_meshes_.end();) {
            if (it->second.seen == frame_) {
                ++it;
                continue;
            }
            if (it->second.capacity > 0) spare_particle_meshes_.emplace(it->second.capacity, it->second.mesh);
            it = particle_meshes_.erase(it);
        }
        ++frame_;
    }
    // Water: each fluid surface's grid, refilled every frame as it ripples.
    void queue_fluids(vm::World& world) {
        if (!world.fluids) return;
        for (vm::Object* fluid : world.fluids->surfaces()) {
            auto& fm = fluid_meshes_[fluid];
            if (!world.fluids->mesh(fluid, particle_vertices_, fm.indices)) continue;
            if (fm.vertex_count != particle_vertices_.size()) {
                fm.mesh = r_.add_mesh(particle_vertices_, fm.indices);
                fm.vertex_count = particle_vertices_.size();
                const vm::Value& skins = world.rt.prop(fluid, "Skins");
                vm::Object* skin = skins.elems.empty() ? nullptr : skins.elems[0].o;
                const GpuMaterial& mat = material(world.rt.packages(), skin ? skin->source : unreal::ObjectHandle{}, 0);
                fm.texture = mat.texture;
                fm.blend = scene::render_blend(mat.blend);
            } else {
                r_.update_mesh(fm.mesh, particle_vertices_);
            }
            r_.draw(fm.mesh, fm.texture, render::Mat4{}, fm.blend);
        }
    }
    struct FluidMesh {
        render::MeshId mesh = 0;
        std::size_t vertex_count = 0;
        render::TextureId texture = 0;
        render::Blend blend = render::Blend::Opaque;
        std::vector<std::uint32_t> indices;
    };
    std::map<vm::Object*, FluidMesh> fluid_meshes_;

    // A mesh emitter's static mesh on the GPU, part by part.
    struct MeshPart {
        render::MeshId mesh;
        render::TextureId texture;
        render::Blend blend;
    };
    const std::vector<MeshPart>& particle_mesh_parts(vm::World& world, vm::Object* mesh) {
        auto it = particle_mesh_parts_.find(mesh);
        if (it != particle_mesh_parts_.end()) return it->second;
        std::vector<MeshPart> parts;
        std::string error;
        if (auto built = mesh->source ? scene::build_static_mesh_parts(world.rt.packages(), mesh->source, error) : std::nullopt) {
            for (const auto& part : *built) {
                const GpuMaterial& mat = material(world.rt.packages(), part.material, 0);
                if (mat.blend == unreal::BlendMode::Modulated) continue;
                parts.push_back({r_.add_mesh(part.vertices, part.indices), mat.texture, scene::render_blend(mat.blend)});
            }
        } else {
            std::fprintf(stderr, "lapifors run: particle mesh %s: %s\n", world.rt.describe(vm::Value::object(mesh)).c_str(), error.c_str());
        }
        return particle_mesh_parts_.emplace(mesh, std::move(parts)).first->second;
    }
    std::map<vm::Object*, std::vector<MeshPart>> particle_mesh_parts_;

    struct ParticleMesh {
        render::MeshId mesh = 0;
        int capacity = -1;
        std::uint64_t seen = 0;
        std::vector<std::uint32_t> indices;
    };
    std::multimap<int, render::MeshId> spare_particle_meshes_;  // by capacity
    std::uint64_t frame_ = 0;
    std::map<vm::Object*, ParticleMesh> particle_meshes_;
    std::map<std::pair<vm::Object*, render::Blend>, render::TextureId> particle_textures_;
    std::vector<render::Vertex> particle_vertices_;

    // A cylinder of radius 1 from z -1 to 1, drawn from both sides, with
    // shading baked into its colour and (for characters) a nose along +X.
    render::MeshId cylinder_mesh(std::array<std::uint8_t, 4> c, bool nose) {
        std::vector<render::Vertex> v;
        std::vector<std::uint32_t> idx;
        auto vert = [&](float x, float y, float z, float shade) {
            render::Vertex p{};
            p.position[0] = x, p.position[1] = y, p.position[2] = z;
            for (int i = 0; i < 3; ++i) p.colour[i] = static_cast<std::uint8_t>(c[static_cast<std::size_t>(i)] * shade);
            p.colour[3] = 255;
            v.push_back(p);
            return static_cast<std::uint32_t>(v.size() - 1);
        };
        auto tri = [&](std::uint32_t a, std::uint32_t b, std::uint32_t d) { idx.insert(idx.end(), {a, b, d, a, d, b}); };
        constexpr int kSides = 20;
        for (int i = 0; i < kSides; ++i) {
            const float a0 = 6.2831853f * i / kSides, a1 = 6.2831853f * (i + 1) / kSides;
            const float shade = 0.55f + 0.45f * (0.5f + 0.5f * std::cos((a0 + a1) / 2 - 0.8f));
            const auto b0 = vert(std::cos(a0), std::sin(a0), -1, shade), b1 = vert(std::cos(a1), std::sin(a1), -1, shade);
            const auto t0 = vert(std::cos(a0), std::sin(a0), 1, shade), t1 = vert(std::cos(a1), std::sin(a1), 1, shade);
            tri(b0, b1, t1);
            tri(b0, t1, t0);
            const auto ct = vert(0, 0, 1, 1.0f), cb = vert(0, 0, -1, 0.4f);
            tri(ct, vert(std::cos(a0), std::sin(a0), 1, 1.0f), vert(std::cos(a1), std::sin(a1), 1, 1.0f));
            tri(cb, vert(std::cos(a1), std::sin(a1), -1, 0.4f), vert(std::cos(a0), std::sin(a0), -1, 0.4f));
        }
        if (nose) {
            const auto tip = vert(1.6f, 0, 0.6f, 1.0f);
            const auto l = vert(0.9f, 0.35f, 0.6f, 0.8f), rr = vert(0.9f, -0.35f, 0.6f, 0.8f);
            const auto up = vert(0.9f, 0, 0.85f, 1.0f), dn = vert(0.9f, 0, 0.35f, 0.6f);
            tri(tip, l, up);
            tri(tip, up, rr);
            tri(tip, rr, dn);
            tri(tip, dn, l);
        }
        return r_.add_mesh(v, idx);
    }

    // Movers (doors, lifts, moving crates) are static mesh actors in the
    // level's scene: their draws follow the actor wherever it is now.
    void place_movers(vm::World& world) {
        vm::Runtime& rt = world.rt;
        // The world can be made anew for the same map, so its movers are
        // looked up every frame (by name, in the scene's actors).
        if (!movers_found_) {
            movers_found_ = true;
            movers_.clear();
            seen_scene_actors_.clear();
            mover_draws_.clear();
            for (const auto& [name, draws] : scene_->actor_draws) mover_draws_[lower(name)] = &draws;
        }
        // Movers, and any other actor of the scene that can change (a placed
        // pickup taken, an actor hidden or moved by script), follow the actor;
        // bStatic ones stay as the scene placed them. Actors once seen stay on
        // the list, so one destroyed is drawn nowhere.
        for (vm::Object* a : world.actors) {
            if (seen_scene_actors_.count(a)) continue;
            seen_scene_actors_.insert(a);
            if (!world.is_mover(a) && rt.prop(a, "bStatic").as_bool() && rt.prop(a, "LumosType").as_int() == 0) continue;
            if (auto it = mover_draws_.find(lower(std::string(vm::name_text(a->name)))); it != mover_draws_.end())
                movers_.push_back({a, it->second});
        }
        constexpr float kRotToRad = 3.14159265358979f / 32768.0f;
        lumos_now_.clear();
        for (const auto& [a, draws] : movers_) {
            render::Mat4 t;
            t.m.fill(0);  // drawn nowhere
            if (actor_drawn(rt, a)) {
                std::array<float, 3> location{}, rotation{}, scale{};
                const vm::Value& l = rt.prop(a, "Location");
                const vm::Value& r = rt.prop(a, "Rotation");
                const vm::Value& s3 = rt.prop(a, "DrawScale3D");
                for (std::size_t i = 0; i < 3; ++i) {
                    if (i < l.elems.size()) location[i] = l.elems[i].as_float();
                    if (i < r.elems.size()) rotation[i] = static_cast<float>(r.elems[i].as_int()) * kRotToRad;
                    scale[i] = i < s3.elems.size() ? s3.elems[i].as_float() : 1.0f;
                }
                if (scale == std::array<float, 3>{0, 0, 0}) scale = {1, 1, 1};
                for (auto& c : scale) c *= rt.prop(a, "DrawScale").as_float();
                t = render::unreal_transform(location, rotation, scale);
            }
            // A Lumos surface drawn see-through: by queue_lumos instead.
            if (const float opacity = lumos_opacity(world, a); opacity < 1 && t.m[15] != 0) {
                lumos_now_.push_back({a, draws, t, opacity});
                t.m.fill(0);
            }
            for (std::size_t d : *draws) scene_->draws[d].transform = t;
        }
    }
    struct LumosDraw {
        vm::Object* actor;
        const std::vector<std::size_t>* draws;
        render::Mat4 transform;
        float opacity;
    };
    std::vector<LumosDraw> lumos_now_;
    std::map<std::pair<vm::Object*, std::size_t>, render::MeshId> lumos_meshes_;
    std::vector<render::Vertex> lumos_vertices_;

    void queue_lumos() {
        for (const LumosDraw& l : lumos_now_)
            for (std::size_t d : *l.draws) {
                const scene::SceneMesh& m = scene_->meshes[scene_->draws[d].mesh];
                if (m.blend == unreal::BlendMode::Modulated) continue;
                faded_vertices(l.opacity, m.vertices, lumos_vertices_);
                auto it = lumos_meshes_.find({l.actor, d});
                if (it == lumos_meshes_.end()) it = lumos_meshes_.emplace(std::make_pair(l.actor, d), r_.add_mesh(lumos_vertices_, m.indices)).first;
                else r_.update_mesh(it->second, lumos_vertices_);
                const render::TextureId tex = m.texture >= 0 ? uploaded_.textures[static_cast<std::size_t>(m.texture)] : r_.white_texture();
                r_.draw(it->second, tex, l.transform,
                        m.blend == unreal::BlendMode::Translucent ? render::Blend::Translucent : render::Blend::Alpha);
            }
    }
    static std::string lower(std::string s) {
        for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }
    std::vector<std::pair<vm::Object*, const std::vector<std::size_t>*>> movers_;
    std::map<std::string, const std::vector<std::size_t>*> mover_draws_;  // by lower-case actor name
    bool movers_found_ = false;
    std::set<vm::Object*> seen_scene_actors_;

    std::array<render::MeshId, 3> cylinders_{};
    bool have_cylinders_ = false;
    // Actors drawn with a skeletal mesh (DrawType DT_Mesh), posed by the
    // animation the game plays on them (the reference pose otherwise), each
    // part with the actor's Skins material for its slot or the mesh's own.
    void queue_actors(vm::World& world) {
        vm::Runtime& rt = world.rt;
        // Actors on another's bone go second, once their base is placed and posed.
        placed_.clear();
        attached_.clear();
        for (vm::Object* a : world.actors) {
            vm::NameId bone = 0;
            if (attachment_base(rt, a, bone)) attached_.push_back(a);
            else queue_actor(world, a);
        }
        // An attachment can carry attachments of its own (a wand's tip): a
        // few rounds place those after their bases.
        for (int round = 0; round < 3 && !attached_.empty(); ++round) {
            std::vector<vm::Object*> waiting;
            for (vm::Object* a : attached_) {
                vm::NameId bone = 0;
                vm::Object* base = attachment_base(rt, a, bone);
                if (placed_.count(base)) queue_actor(world, a);
                else waiting.push_back(a);
            }
            attached_.swap(waiting);
        }
    }

    void queue_actor(vm::World& world, vm::Object* a) {
        vm::Runtime& rt = world.rt;
        if (!actor_drawn(rt, a)) return;
        if (rt.prop(a, "DrawType").as_int() == 8) {
            queue_static_mesh_actor(world, a);
            return;
        }
        if (rt.prop(a, "DrawType").as_int() != 2) return;
        vm::Object* mesh = rt.prop(a, "Mesh").o;
        if (!mesh || !mesh->source) return;
        auto mit = models_.find(mesh);
        if (mit == models_.end()) {
            std::string error;
            auto model = scene::build_actor_model(rt.packages(), mesh->source, error);
            if (!model) std::fprintf(stderr, "lapifors run: cannot draw mesh %s: %s\n", rt.describe(vm::Value::object(mesh)).c_str(), error.c_str());
            mit = models_.emplace(mesh, model ? std::make_shared<scene::ActorModel>(std::move(*model)) : nullptr).first;
        }
        const auto& model = mit->second;
        if (!model) return;
        // Each actor has its own copy of the geometry on the GPU, since each is posed.
        auto it = actors_.find(a);
        if (it == actors_.end() || it->second.model != model) {
            UploadedActor up;
            up.model = model;
            for (const auto& m : model->drawable.meshes) up.parts.push_back(r_.add_mesh(m.vertices, m.indices));
            up.bones = unreal::reference_pose(model->mesh);
            for (const auto& m : model->drawable.meshes)
                for (const auto& vert : m.vertices)
                    up.radius = std::max(up.radius, std::sqrt(vert.position[0] * vert.position[0] + vert.position[1] * vert.position[1] +
                                                              vert.position[2] * vert.position[2]));
            it = actors_.insert_or_assign(a, std::move(up)).first;
        }
        UploadedActor& up = it->second;
        // Where it is drawn (on its base's bone if it is attached to one).
        render::Mat4 t;
        vm::NameId bone_name = 0;
        if (vm::Object* base = attachment_base(rt, a, bone_name)) {
            const auto bp = placed_.find(base);
            const auto bu = actors_.find(base);
            if (bp == placed_.end() || bu == actors_.end()) return;
            const int bone = scene::find_bone(*bu->second.model, vm::name_text(bone_name));
            if (bone < 0 || static_cast<std::size_t>(bone) >= bu->second.bones.size()) return;
            t = attached_mesh_transform(rt, a, model->drawable, bp->second, bu->second.bones[static_cast<std::size_t>(bone)]);
        } else {
            t = actor_mesh_transform(rt, a, model->drawable);
        }
        // Nowhere near the screen: neither posed nor drawn (posing every
        // character in a big level each frame took longer than the game's
        // tick). It is posed again once in view; what is attached to it is
        // left out with it. Twice the reference pose's reach, and a little
        // more, allows for animations that stretch further.
        {
            float scale = 0;
            for (int c = 0; c < 3; ++c)
                scale = std::max(scale, std::sqrt(t.m[4 * c] * t.m[4 * c] + t.m[4 * c + 1] * t.m[4 * c + 1] + t.m[4 * c + 2] * t.m[4 * c + 2]));
            if (outside_view({t.m[12], t.m[13], t.m[14]}, 2.0f * up.radius * scale + 64.0f)) return;
        }
        // Posed by every animation channel playing on it, when any changed.
        std::vector<scene::AnimLayer> layers = actor_anim_layers(world, a);
        std::vector<scene::BoneTurn> turns = actor_bone_turns(world, a);
        const auto same_turns = [](const std::vector<scene::BoneTurn>& x, const std::vector<scene::BoneTurn>& y) {
            if (x.size() != y.size()) return false;
            for (std::size_t i = 0; i < x.size(); ++i)
                if (x[i].bone != y[i].bone || x[i].pitch != y[i].pitch || x[i].yaw != y[i].yaw || x[i].roll != y[i].roll ||
                    x[i].alpha != y[i].alpha)
                    return false;
            return true;
        };
        const auto same = [](const std::vector<scene::AnimLayer>& x, const std::vector<scene::AnimLayer>& y) {
            if (x.size() != y.size()) return false;
            for (std::size_t i = 0; i < x.size(); ++i)
                if (x[i].sequence != y[i].sequence || x[i].frame != y[i].frame || x[i].alpha != y[i].alpha || x[i].bone != y[i].bone)
                    return false;
            return true;
        };
        const auto tint = actor_skin_tint(rt, a);
        bool reupload = tint != up.tint;
        if (!layers.empty() && (!same(layers, up.layers) || !same_turns(turns, up.turns)) &&
            scene::pose_actor_layers(*model, layers, posed_, bones_, turns)) {
            up.posed.swap(posed_);  // posed_ is scratch: its old buffers are reused next time
            up.bones.swap(bones_);
            up.layers = std::move(layers);
            up.turns = std::move(turns);
            reupload = true;
        }
        if (reupload) {
            // Posed vertices (or the reference pose), in the actor's tint.
            for (std::size_t p = 0; p < up.parts.size(); ++p) {
                const auto& verts = p < up.posed.size() ? up.posed[p] : model->drawable.meshes[p].vertices;
                if (neutral_tint(tint)) r_.update_mesh(up.parts[p], verts);
                else r_.update_mesh(up.parts[p], tinted(verts, tint));
            }
            up.tint = tint;
        }
        placed_[a] = t;
        for (std::size_t p = 0; p < up.parts.size(); ++p) {
            const unreal::ObjectHandle source = actor_part_material(rt, a, model->drawable, p);
            const GpuMaterial& mat = material(rt.packages(), source, model->drawable.poly_flags[p]);
            const auto styled = style_blend(rt, a);
            if (!styled && mat.blend == unreal::BlendMode::Modulated) continue;  // shadows and decals: not yet
            r_.draw(up.parts[p], mat.texture, t, styled.value_or(render::Blend::Opaque));
        }
    }

    // An actor drawn with a static mesh (DrawType DT_StaticMesh) that is not
    // part of the level's scene: one spawned at run time (a Bertie Bott's
    // bean from a chest). Each section takes the actor's Skins entry for it
    // when it has one, else the mesh's own material.
    void queue_static_mesh_actor(vm::World& world, vm::Object* a) {
        vm::Runtime& rt = world.rt;
        vm::Object* mesh = rt.prop(a, "StaticMesh").o;
        if (!mesh || !mesh->source) return;
        if (scene_ && scene_->actor_draws.count(std::string(vm::name_text(a->name)))) return;  // the scene draws it
        auto it = static_mesh_parts_.find(mesh);
        if (it == static_mesh_parts_.end()) {
            std::vector<StaticPart> parts;
            std::string error;
            if (auto built = scene::build_static_mesh_parts(rt.packages(), mesh->source, error)) {
                for (const auto& part : *built) parts.push_back({r_.add_mesh(part.vertices, part.indices), part.material, part.vertices, part.indices});
            } else {
                std::fprintf(stderr, "lapifors run: static mesh %s: %s\n", rt.describe(vm::Value::object(mesh)).c_str(), error.c_str());
            }
            it = static_mesh_parts_.emplace(mesh, std::move(parts)).first;
        }
        constexpr float kRotToRad = 3.14159265358979f / 32768.0f;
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
        const render::Mat4 t = render::unreal_transform(location, rotation, scale);
        const vm::Value& skins = rt.prop(a, "Skins");
        const float opacity = lumos_opacity(world, a);
        for (std::size_t p = 0; p < it->second.size(); ++p) {
            unreal::ObjectHandle source = it->second[p].material;
            if (p < skins.elems.size() && skins.elems[p].o && skins.elems[p].o->source) source = skins.elems[p].o->source;
            const GpuMaterial& mat = material(rt.packages(), source, 0);
            if (mat.blend == unreal::BlendMode::Modulated) continue;
            // A Lumos surface drawn see-through (see lumos_opacity).
            if (opacity < 1) {
                const StaticPart& part = it->second[p];
                faded_vertices(opacity, part.vertices, lumos_vertices_);
                auto lm = lumos_actor_meshes_.find({a, p});
                if (lm == lumos_actor_meshes_.end())
                    lm = lumos_actor_meshes_.emplace(std::make_pair(a, p), r_.add_mesh(lumos_vertices_, part.indices)).first;
                else r_.update_mesh(lm->second, lumos_vertices_);
                r_.draw(lm->second, mat.texture, t,
                        mat.blend == unreal::BlendMode::Translucent ? render::Blend::Translucent : render::Blend::Alpha);
                continue;
            }
            r_.draw(it->second[p].mesh, mat.texture, t, style_blend(rt, a).value_or(scene::render_blend(mat.blend)));
        }
    }
    // Actor.Style: UE2 draws an actor's mesh in its render style when that is
    // not STY_Normal (a Spongify pad's rug, SpongifySheet, is STY_Translucent);
    // STY_Normal leaves each material its own.
    static std::optional<render::Blend> style_blend(vm::Runtime& rt, vm::Object* a) {
        switch (rt.prop(a, "Style").as_int()) {
            case vm::kStyleMasked: return render::Blend::Masked;
            case vm::kStyleTranslucent: return render::Blend::Translucent;
            case vm::kStyleModulated: return render::Blend::Modulated;
            case vm::kStyleAlpha: case vm::kStyleParticle: case vm::kStyleAlphaZ: return render::Blend::Alpha;
            case vm::kStyleAdditive: return render::Blend::Additive;
            default: return std::nullopt;
        }
    }
    std::map<std::pair<vm::Object*, std::size_t>, render::MeshId> lumos_actor_meshes_;
    FireUploads fire_;  // level, actor and particle textures that are fire textures
    struct StaticPart {
        render::MeshId mesh;
        unreal::ObjectHandle material;
        std::vector<render::Vertex> vertices;  // kept for Lumos surfaces, which fade per vertex
        std::vector<std::uint32_t> indices;
    };
    std::map<vm::Object*, std::vector<StaticPart>> static_mesh_parts_;

    // A material on the GPU, decoded once and shared by every actor using it
    // with the same poly flags. No material draws white.
    struct GpuMaterial {
        render::TextureId texture;
        unreal::BlendMode blend = unreal::BlendMode::Opaque;
        // A movie texture's Bink file, playing in a loop (shared, so copies
        // of this entry show the same frame).
        std::shared_ptr<media::Movie> movie;
        int width = 0, height = 0;
        std::uint64_t serial = 0;
    };
    // Moves every movie texture on by the game time since the last frame.
    void play_movie_textures(double now) {
        const double dt = last_time_ < 0 ? 0 : std::clamp(now - last_time_, 0.0, 0.25);
        last_time_ = now;
        for (auto& [name, movie] : movie_players_) {
            if (!movie || movie->advance(dt) || !movie->finished()) continue;
            movie->rewind();
            movie->advance(0);
        }
        for (auto& [key, m] : materials_) {
            if (!m.movie) continue;
            if (m.movie->frame_serial() == m.serial || m.movie->frame().empty()) continue;
            m.serial = m.movie->frame_serial();
            if (m.movie->width() == m.width && m.movie->height() == m.height) {
                r_.update_texture(m.texture, m.movie->frame(), m.width, m.height);
            } else {
                m.width = m.movie->width(), m.height = m.movie->height();
                m.texture = r_.add_texture(m.movie->frame(), m.width, m.height);
            }
        }
    }
    fs::path find_movie(const std::string& name) const {
        const std::string file = to_lower(path_to_utf8(path_from_utf8(name).filename()));
        std::error_code ec;
        const fs::path game = loaded_.parent_path().parent_path();
        for (const auto& dir : {game / "Movies", game / "movies"}) {
            for (const auto& e : fs::directory_iterator(dir, ec))
                if (to_lower(path_to_utf8(e.path().filename())) == file) return e.path();
            if (!ec) break;
        }
        return {};
    }
    double last_time_ = -1;
    const GpuMaterial& material(unreal::PackageSet& set, unreal::ObjectHandle source, std::uint32_t poly_flags) {
        const auto key = std::make_tuple(source.pkg, source.ref, poly_flags);
        if (auto it = materials_.find(key); it != materials_.end()) return it->second;
        GpuMaterial m{r_.white_texture()};
        if (source) {
            std::string error;
            if (auto mat = scene::load_actor_material(set, source, poly_flags, error)) {
                m.texture = r_.add_texture(mat->image.rgba, mat->image.width, mat->image.height);
                fire_.add(mat->image, m.texture);
                m.blend = mat->blend;
                m.width = mat->image.width, m.height = mat->image.height;
                if (!mat->movie.empty()) {
                    // Every material showing this movie shares one player.
                    auto [player, fresh] = movie_players_.try_emplace(to_lower(mat->movie));
                    if (fresh) {
                        const fs::path file = find_movie(mat->movie);
                        if (!file.empty()) player->second = media::Movie::open(file, error);
                        if (!player->second)
                            std::fprintf(stderr, "lapifors run: movie texture %s: %s\n", mat->movie.c_str(), file.empty() ? "not found" : error.c_str());
                    }
                    m.movie = player->second;
                }
            } else {
                std::fprintf(stderr, "lapifors run: material %s: %s\n", source.pkg->object_path(source.ref).c_str(), error.c_str());
            }
        }
        return materials_.emplace(key, m).first->second;
    }

    struct UploadedActor {
        std::shared_ptr<scene::ActorModel> model;
        std::vector<render::MeshId> parts;
        std::vector<unreal::BoneTransform> bones;  // as last posed (mesh space)
        std::vector<scene::AnimLayer> layers;      // what it was last posed with
        std::vector<scene::BoneTurn> turns;
        std::vector<std::vector<render::Vertex>> posed;  // as last posed, per part (empty: reference pose)
        std::array<float, 3> tint{1, 1, 1};              // the skin tint its vertices have
        float radius = 0;  // how far its reference pose reaches from the mesh origin (mesh space)
    };
    // The view's frustum this frame, as six planes (inside: a.x + b.y + c.z +
    // d >= 0), for leaving out characters nowhere near the screen.
    std::array<std::array<float, 4>, 6> frustum_{};
    bool have_frustum_ = false;
    void set_frustum(const render::Mat4& vp) {
        // Gribb and Hartmann: the clip-space planes from the matrix's rows
        // (column-major; depth 0..1).
        const auto row = [&](int i) { return std::array<float, 4>{vp.m[i], vp.m[4 + i], vp.m[8 + i], vp.m[12 + i]}; };
        const auto r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
        const auto add = [](const std::array<float, 4>& a, const std::array<float, 4>& b, float k) {
            return std::array<float, 4>{a[0] + k * b[0], a[1] + k * b[1], a[2] + k * b[2], a[3] + k * b[3]};
        };
        frustum_ = {add(r3, r0, 1), add(r3, r0, -1), add(r3, r1, 1), add(r3, r1, -1), r2, add(r3, r2, -1)};
        for (auto& pl : frustum_) {
            const float l = std::sqrt(pl[0] * pl[0] + pl[1] * pl[1] + pl[2] * pl[2]);
            if (l > 0)
                for (float& c : pl) c /= l;
        }
        have_frustum_ = true;
    }
    // Whether a sphere is wholly outside the view.
    bool outside_view(const std::array<float, 3>& c, float r) const {
        if (!have_frustum_) return false;
        for (const auto& pl : frustum_)
            if (pl[0] * c[0] + pl[1] * c[1] + pl[2] * c[2] + pl[3] < -r) return true;
        return false;
    }
    std::map<vm::Object*, render::Mat4> placed_;  // this frame: actor -> mesh to world
    std::vector<vm::Object*> attached_;
    std::vector<unreal::BoneTransform> bones_;
    std::map<vm::Object*, std::shared_ptr<scene::ActorModel>> models_;
    std::map<vm::Object*, UploadedActor> actors_;
    std::map<std::tuple<const unreal::Package*, unreal::ObjectRef, std::uint32_t>, GpuMaterial> materials_;
    std::map<std::string, std::shared_ptr<media::Movie>> movie_players_;  // by lower-case file name
    std::vector<std::vector<render::Vertex>> posed_;

    render::Renderer& r_;
    fs::path loaded_;
    int serial_ = 0;
    std::optional<scene::Scene> scene_;
    std::vector<vm::Object*> material_switches_;  // the game's object for each of scene_->material_switches
    UploadedScene uploaded_;
};

fs::path find_in(const fs::path& dir, const std::string& name) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (iequals(path_to_utf8(e.path().filename()), name)) return e.path();
    return {};
}

// The GPU's 2D layer against the CPU compositor, on a layer made up here.
int run_test(const std::string& out) {
    constexpr int W = 160, H = 120;
    std::string error;
    auto renderer = render::Renderer::create_offscreen(W, H, error);
    if (!renderer) {
        std::fprintf(stderr, "lapifors run: %s\n", error.c_str());
        return kNoGpu;
    }
    unreal::RgbaImage checker;
    checker.width = 64, checker.height = 64;  // drawn 1:1, so filtering cannot differ
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            const bool on = ((x / 16) + (y / 16)) % 2 == 0;
            checker.rgba.insert(checker.rgba.end(), {std::uint8_t(on ? 240 : 20), 90, std::uint8_t(on ? 20 : 200), 255});
        }
    vm::DrawList list;
    list.width = W, list.height = H;
    auto rect = [&](float x, float y, float w, float h, std::array<std::uint8_t, 4> c, std::uint8_t style) {
        vm::DrawItem it;
        it.x = x, it.y = y, it.w = w, it.h = h, it.color = c, it.style = style;
        list.items.push_back(it);
    };
    rect(0, 0, W, H, {60, 80, 100, 255}, vm::kStyleNormal);
    vm::DrawItem img;
    img.image = &checker;
    img.image_version = 1;
    img.x = 8, img.y = 8, img.w = 64, img.h = 64, img.ul = 64, img.vl = 64;
    list.items.push_back(img);
    rect(80, 8, 32, 32, {200, 40, 40, 128}, vm::kStyleAlpha);
    rect(120, 8, 32, 32, {40, 200, 40, 255}, vm::kStyleAdditive);
    rect(80, 48, 32, 32, {128, 128, 128, 255}, vm::kStyleTranslucent);
    rect(120, 48, 32, 32, {200, 200, 64, 255}, vm::kStyleModulated);
    rect(8, 88, 144, 24, {250, 250, 250, 255}, vm::kStyleMasked);

    vm::Runtime rt(fs::path("."));
    DrawListRenderer draw2d(rt, *renderer);
    draw2d.draw(list);
    int w = 0, h = 0;
    std::vector<std::uint8_t> gpu;
    if (renderer->render_frame(render::Mat4{}, {0, 0, 0, 1}, error)) gpu = renderer->read_pixels(w, h, error);
    if (gpu.empty() || w != W || h != H) {
        std::fprintf(stderr, "lapifors run: cannot draw: %s\n", error.c_str());
        return 1;
    }
    vm::SoftwareCanvas soft(rt);
    const std::vector<std::uint8_t> cpu = soft.draw(list);
    // Edges may round differently; count pixels that differ by much.
    int bad = 0;
    for (std::size_t i = 0; i + 3 < gpu.size(); i += 4) {
        int worst = 0;
        for (int c = 0; c < 3; ++c) worst = std::max(worst, std::abs(int(gpu[i + c]) - int(cpu[i + c])));
        if (worst > 24) ++bad;
    }
    if (!write_png(path_from_utf8(out), gpu, W, H)) {
        std::fprintf(stderr, "lapifors run: cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("2D layer: %s, %d of %d pixels differ from the CPU drawing\n", renderer->driver().c_str(), bad, W * H);
    return bad <= W * H / 100 ? 0 : 1;
}

}  // namespace

int run_run(std::span<char*> args_in) {
    if (args_in.size() == 2 && std::string_view(args_in[0]) == "--test") return run_test(args_in[1]);
    // With no system folder (only options, or nothing), play the imported game.
    std::vector<char*> with_default;
    std::string default_system;
    if (args_in.empty() || std::string_view(args_in[0]).starts_with("--")) {
        const fs::path found = imported_system_dir();
        if (found.empty()) {
            std::fprintf(stderr,
                         "lapifors run: no imported game in %s\n"
                         "Import it first: lapifors import <disc image or game folder>\n\n",
                         path_to_utf8(user_data_dir() / "hp3").c_str());
            return usage();
        }
        default_system = path_to_utf8(found);
        with_default.push_back(default_system.data());
        with_default.insert(with_default.end(), args_in.begin(), args_in.end());
    }
    std::span<char*> args = with_default.empty() ? args_in : std::span<char*>(with_default);
    const fs::path system = path_from_utf8(args[0]);
    std::string map_arg, shot;
    float seconds = 0;
    int width = 0, height = 0;
    bool debug_console = false, show_collision = false, dev_tools = false;
    bool force_fullscreen = false, force_windowed = false;
    int vsync_arg = -1, fps_arg = -1;
    std::vector<char*> rest;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (std::string_view(args[i]) == "--debug-console") debug_console = true;
        else if (std::string_view(args[i]) == "--skip-cutscenes") {}  // always on now; still accepted
        else if (std::string_view(args[i]) == "--show-collision") show_collision = true;
        else if (std::string_view(args[i]) == "--dev-tools") dev_tools = true;
        else if (std::string_view(args[i]) == "--fullscreen") force_fullscreen = true;
        else if (std::string_view(args[i]) == "--windowed") force_windowed = true;
        else if (std::string_view(args[i]) == "--no-vsync") vsync_arg = 0;
        else rest.push_back(args[i]);
    }
    args = rest;
    for (std::size_t i = 1; i + 1 < args.size(); i += 2) {
        const std::string_view opt = args[i];
        if (opt == "--map") map_arg = args[i + 1];
        else if (opt == "--screenshot") shot = args[i + 1];
        else if (opt == "--seconds") seconds = static_cast<float>(std::atof(args[i + 1]));
        else if (opt == "--fps") fps_arg = std::max(0, std::atoi(args[i + 1]));
        else if (opt == "--size") {
            if (std::sscanf(args[i + 1], "%dx%d", &width, &height) != 2) return usage();
        } else
            return usage();
    }
    if (args.size() % 2 == 0) return usage();

    vm::Runtime rt(system);
    rt.log = [](const std::string& m) {
        static std::map<std::string, int> seen;
        if (++seen[m] <= 3) std::fprintf(stderr, "log: %s\n", m.c_str());
    };
    vm::register_core_natives(rt);
    vm::register_engine_natives(rt);
    vm::register_canvas_natives(rt);
    vm::register_gui_natives(rt);
    vm::register_engine_loop_natives(rt);

    // The first map: --map, else the game's LocalMap, in the Maps folder.
    fs::path map = path_from_utf8(map_arg);
    if (map_arg.empty() || !fs::exists(map)) {
        const std::string name = map_arg.empty() ? rt.config().get("URL", "LocalMap").value_or("HP_Preamble.unr") : map_arg;
        fs::path maps = find_in(system.parent_path(), "Maps");
        map = maps.empty() ? fs::path() : find_in(maps, name.find('.') == std::string::npos ? name + ".unr" : name);
        if (map.empty()) {
            std::fprintf(stderr, "lapifors run: cannot find the map %s\n", name.c_str());
            return 1;
        }
    }
    // Full screen when the player chose it in Lapifors' options (the game's
    // own default is full screen; a window is Lapifors' default; a --size
    // asks for a window).
    // --fullscreen / --windowed (from the launcher, say) decide it outright.
    const bool start_fullscreen =
        force_fullscreen ||
        (!force_windowed && !width &&
         iequals(rt.player_setting("System", "WinDrv.WindowsClient", "StartupFullscreen").value_or(""), "True"));
    if (!width || !height) {
        const char* prefix = start_fullscreen ? "Fullscreen" : "Windowed";
        width = std::atoi(rt.config().get("WinDrv.WindowsClient", std::string(prefix) + "ViewportX").value_or("640").c_str());
        height = std::atoi(rt.config().get("WinDrv.WindowsClient", std::string(prefix) + "ViewportY").value_or("480").c_str());
        if (width < 320 || height < 240) width = 640, height = 480;
    }

    const bool headless = !shot.empty();
    SDL_Window* window = nullptr;
    std::unique_ptr<render::Renderer> renderer;
    std::string error;
    if (headless) {
        renderer = render::Renderer::create_offscreen(width, height, error);
    } else {
        // Held keys repeat instead of opening the macOS accents popup (typing stays on for the console).
        SDL_SetHint(SDL_HINT_MAC_PRESS_AND_HOLD, "0");
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            std::fprintf(stderr, "lapifors run: cannot start video: %s\n", SDL_GetError());
            return kNoGpu;
        }
        // Twice the game's size (it was made for small screens), but no
        // bigger than the screen.
        float scale = 2;
        SDL_Rect usable{};
        if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable) && usable.w > 0 && usable.h > 0)
            scale = std::min({2.0f, 0.92f * static_cast<float>(usable.w) / static_cast<float>(width),
                              0.92f * static_cast<float>(usable.h) / static_cast<float>(height)});
        scale = std::max(scale, 0.25f);
        window = SDL_CreateWindow("Lapifors", static_cast<int>(static_cast<float>(width) * scale),
                                  static_cast<int>(static_cast<float>(height) * scale),
                                  SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (window) set_game_window_icon(window);
        if (window && start_fullscreen) SDL_SetWindowFullscreen(window, true);
        if (window) renderer = render::Renderer::create_for_window(window, error);
        else error = SDL_GetError();
    }
    if (!renderer) {
        std::fprintf(stderr, "lapifors run: %s\n", error.c_str());
        if (window) SDL_DestroyWindow(window);
        return kNoGpu;
    }
    if (window) {
        SDL_HideCursor();  // the game draws its own
        // The mouse turns the camera, as in the game: the window keeps the
        // pointer and reports movement; the menus' pointer is tracked here.
        SDL_SetWindowRelativeMouseMode(window, true);
        // Text input stays off: on macOS it opens the accents popup when a
        // key is held. Typed characters come from key presses instead.
        SDL_StopTextInput(window);
    }

    int rc = 0;
    {
        vm::GameEngine engine(rt);
        engine.set_fast_forward_budget(100);  // a skipped unskippable cutscene runs on, unseen, while the window stays responsive
        if (debug_console) engine.enable_debug_console();
        engine.dev_tools().enabled = dev_tools;
        engine.dev_tools().show_collision = show_collision;
        // A new screen size from the options menu: the game lays itself out
        // at that size; the window keeps its scale (or goes full screen).
        engine.on_set_resolution = [&](int w, int h, bool full) {
            if (!window) return;
            if (w <= 0 || h <= 0) {  // only the mode changes
                SDL_SetWindowFullscreen(window, full);
                return;
            }
            int ww = 0, wh = 0;
            SDL_GetWindowSize(window, &ww, &wh);
            float scale = static_cast<float>(ww) / static_cast<float>(std::max(1, width));
            // Big sizes (1920x1080 and up) would not fit at the old scale.
            SDL_Rect usable{};
            if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &usable) && usable.w > 0 && usable.h > 0)
                scale = std::min({scale, 0.92f * static_cast<float>(usable.w) / static_cast<float>(w),
                                  0.92f * static_cast<float>(usable.h) / static_cast<float>(h)});
            width = w;
            height = h;
            SDL_SetWindowFullscreen(window, full);
            if (!full) SDL_SetWindowSize(window, static_cast<int>(static_cast<float>(w) * scale), static_cast<int>(static_cast<float>(h) * scale));
        };
        engine.fullscreen = start_fullscreen;
        // After the engine, so that it stops before the mixer goes.
        std::optional<SoundOut> sound;
        if (!headless) sound.emplace(engine.mixer());
        if (!engine.start(map, error)) {
            std::fprintf(stderr, "lapifors run: %s\n", error.c_str());
            rc = 1;
        } else {
            DrawListRenderer draw2d(rt, *renderer);
            LevelView level(*renderer);
            vm::DrawList frame;
            const std::array<float, 4> black{0, 0, 0, 1};
            if (headless) {
                const float dt = 1.0f / 30;
                for (float t = 0; t < seconds && !engine.quit_requested(); t += dt) engine.tick(dt);
                renderer->set_anisotropy(engine.enhanced().settings.anisotropy);
                renderer->set_msaa(engine.enhanced().settings.msaa);
                const render::Mat4 vp = level.queue(engine, width, height);
                if (engine.dev_tools().show_collision) level.queue_debug_shapes(engine);
                engine.draw(width, height, frame);
                draw2d.draw(frame);
                int w = 0, h = 0;
                std::vector<std::uint8_t> px;
                if (renderer->render_frame(vp, black, error)) px = renderer->read_pixels(w, h, error);
                if (px.empty() || !write_png(path_from_utf8(shot), px, w, h)) {
                    std::fprintf(stderr, "lapifors run: cannot save %s: %s\n", shot.c_str(), error.c_str());
                    rc = 1;
                }
            } else {
                Uint64 last = SDL_GetTicksNS();
                double pending = 0;  // game time not yet ticked, seconds
                Uint64 next_frame = last;
                // Options > Advanced (Frame Rate, Vertical Sync, Texture
                // Filtering), or --fps / --no-vsync: applied when they change.
                // The game logic always ticks 60 times a second; these only
                // say how the screen is drawn.
                int applied_serial = -1;
                app::Gamepad gamepad;
                engine.blend_frames = true;
                Uint64 frame_ns = 0;
                bool running = true;
                float cursor_x = static_cast<float>(width) / 2, cursor_y = static_cast<float>(height) / 2;
                while (running && !engine.quit_requested()) {
                    if (const vm::EnhancedSettings& es = engine.enhanced().settings; es.serial != applied_serial) {
                        applied_serial = es.serial;
                        const int limit = fps_arg >= 0 ? fps_arg : es.frame_rate_limit;
                        frame_ns = limit > 0 ? 1000000000ull / static_cast<Uint64>(limit) : 0;
                        const bool vsync = vsync_arg >= 0 ? vsync_arg != 0 : es.vsync;
                        if (!renderer->set_vsync(vsync) && !vsync)
                            std::fprintf(stderr, "lapifors run: this GPU cannot turn off vsync; keeping it on\n");
                        renderer->set_anisotropy(es.anisotropy);
                        if (const int got = renderer->set_msaa(es.msaa); got != es.msaa && es.msaa > 1)
                            std::fprintf(stderr, "lapifors run: anti-aliasing at %dx (the most this GPU offers)\n", got);
                    }
                    SDL_Event ev;
                    int ww = 1, wh = 1;
                    SDL_GetWindowSize(window, &ww, &wh);
                    const float sx = static_cast<float>(width) / static_cast<float>(std::max(1, ww));
                    const float sy = static_cast<float>(height) / static_cast<float>(std::max(1, wh));
                    while (SDL_PollEvent(&ev)) {
                        switch (ev.type) {
                            case SDL_EVENT_QUIT: running = false; break;
                            case SDL_EVENT_MOUSE_MOTION:
                                if (SDL_GetWindowRelativeMouseMode(window)) {
                                    cursor_x = std::clamp(cursor_x + ev.motion.xrel * sx, 0.0f, static_cast<float>(width - 1));
                                    cursor_y = std::clamp(cursor_y + ev.motion.yrel * sy, 0.0f, static_cast<float>(height - 1));
                                    engine.mouse_look(ev.motion.xrel, ev.motion.yrel);
                                } else {
                                    cursor_x = ev.motion.x * sx, cursor_y = ev.motion.y * sy;
                                }
                                engine.mouse_move(cursor_x, cursor_y);
                                break;
                            case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
                                const int key = ev.button.button == SDL_BUTTON_LEFT    ? kLeftMouse
                                                : ev.button.button == SDL_BUTTON_RIGHT ? kRightMouse
                                                                                       : kMiddleMouse;
                                if (!SDL_GetWindowRelativeMouseMode(window)) cursor_x = ev.button.x * sx, cursor_y = ev.button.y * sy;
                                engine.mouse_move(cursor_x, cursor_y);
                                engine.key_event(key, ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? kPress : kRelease);
                                break;
                            }
                            case SDL_EVENT_MOUSE_WHEEL: {
                                const int key = ev.wheel.y > 0 ? kWheelUp : kWheelDown;
                                engine.key_event(key, kPress);
                                engine.key_event(key, kRelease);
                                break;
                            }
                            // The window's own full-screen button (macOS).
                            case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: engine.fullscreen = true; break;
                            case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: engine.fullscreen = false; break;
                            case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
                                const bool down = ev.type == SDL_EVENT_KEY_DOWN;
                                // Alt+Enter switches between a window and full screen.
                                if (down && !ev.key.repeat && (ev.key.mod & SDL_KMOD_ALT) &&
                                    (ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER)) {
                                    engine.exec("togglefullscreen");
                                    break;
                                }
                                if (!ev.key.repeat)
                                    if (const int key = unreal_key(ev.key.key)) engine.key_event(key, down ? kPress : kRelease);
                                // The character the key types (shift applied), repeating while held.
                                if (down && !(ev.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
                                    const SDL_Keycode typed = SDL_GetKeyFromScancode(ev.key.scancode, ev.key.mod, false);
                                    if (typed >= 0x20 && typed < 0x7F) {
                                        const char c = static_cast<char>(typed);
                                        engine.key_type(static_cast<unsigned char>(c), std::string(1, c));
                                    }
                                }
                                break;
                            }
                            default: break;
                        }
                    }
                    const Uint64 now = SDL_GetTicksNS();
                    // A game controller, if the Controller option is on.
                    gamepad.update(engine, engine.enhanced().settings.controller,
                                   static_cast<float>(std::min(static_cast<double>(now - last) / 1e9, 0.1)), cursor_x, cursor_y,
                                   width, height);
                    engine.enhanced().controller_prompts = engine.enhanced().settings.controller && gamepad.connected();
                    // As much game time as passed, at most a tenth of a second
                    // (a stall, a window drag), in whole ticks of the game's
                    // own rate; what is left over carries to the next frame.
                    pending += std::min(static_cast<double>(now - last) / 1e9, 0.1);
                    last = now;
                    if (engine.fast_forwarding()) {
                        engine.tick(static_cast<float>(kTick));  // runs as much skipped cutscene as a frame allows
                        pending = 0;
                    } else if (pending >= 3 * kTick) {
                        // Too slow to keep up (a big level on a slow machine):
                        // one longer tick, as UE2 ticks with whatever time the
                        // frame took, so the game keeps to real time.
                        engine.tick(static_cast<float>(pending));
                        pending = 0;
                    } else {
                        while (pending >= kTick) {
                            engine.tick(static_cast<float>(kTick));
                            pending -= kTick;
                        }
                    }
                    int pw = width, ph = height;
                    SDL_GetWindowSizeInPixels(window, &pw, &ph);
                    // The world part way from the last tick to the next one
                    // (drawn a tick behind, so always between two real ticks).
                    // A skipped cutscene that the game makes unskippable runs
                    // on unseen (GameEngine::tick): the world is not drawn
                    // until it is over, only the HUD, which shows the game's
                    // bypass hourglass on black as for any skipped cutscene.
                    render::Mat4 vp{};
                    if (!engine.fast_forwarding()) {
                        engine.begin_blend(static_cast<float>(pending / kTick));
                        vp = level.queue(engine, pw, ph);
                        if (engine.dev_tools().show_collision) level.queue_debug_shapes(engine);
                        engine.end_blend();
                    }
                    engine.draw(width, height, frame);
                    draw2d.draw(frame);
                    if (!renderer->render_frame(vp, black, error)) {
                        std::fprintf(stderr, "lapifors run: %s\n", error.c_str());
                        rc = 1;
                        break;
                    }
                    // A frame-rate limit: wait out the rest of this frame's time.
                    if (frame_ns > 0) {
                        next_frame += frame_ns;
                        const Uint64 after = SDL_GetTicksNS();
                        if (next_frame > after) SDL_DelayPrecise(next_frame - after);
                        else next_frame = after;  // fell behind: start counting again
                    }
                }
            }
        }
    }
    renderer.reset();
    if (window) SDL_DestroyWindow(window);
    if (!headless) SDL_Quit();
    return rc;
}

}  // namespace lapifors
