// `lapifors fly`: fly freely through a map, drawn with the GPU renderer.
//
// WASD move, mouse looks, Space/C up/down, Shift faster, Esc quits.

#include "app/commands.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>
#include <miniz.h>

#include "platform/paths.h"
#include "render/renderer.h"
#include "scene/level_scene.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using render::Mat4;
using render::Renderer;

constexpr int kNoGpu = 3;  // exit code when no GPU can be used (tests skip on it)
constexpr std::array<float, 4> kSky{0.18f, 0.2f, 0.26f, 1.0f};

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors fly <map.unr> [--screenshot FILE] [--size WxH]\n"
                 "       lapifors fly --test FILE\n"
                 "\n"
                 "Opens a window and flies through a map's level geometry and static meshes.\n"
                 "  W/A/S/D     move          mouse    look\n"
                 "  Space/C     up/down       Shift    move faster\n"
                 "  Esc         quit\n"
                 "\n"
                 "--screenshot renders one frame from the player start to a PNG and exits.\n"
                 "--test renders a built-in scene (no game data) to a PNG, to check the GPU.\n"
                 "Exit code %d means no usable GPU was found.\n",
                 kNoGpu);
    return 1;
}

bool write_png(const fs::path& path, const std::vector<std::uint8_t>& rgba, int w, int h) {
    std::size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(rgba.data(), w, h, 4, &len);
    if (!png) return false;
    std::FILE* f = nullptr;
#ifdef _WIN32
    _wfopen_s(&f, path.c_str(), L"wb");
#else
    f = std::fopen(path.c_str(), "wb");
#endif
    bool ok = f && std::fwrite(png, 1, len, f) == len;
    if (f) std::fclose(f);
    mz_free(png);
    return ok;
}

struct Camera {
    std::array<float, 3> eye{};
    float yaw = 0, pitch = 0;
    Mat4 view_projection(int w, int h) const {
        const float aspect = h > 0 ? static_cast<float>(w) / static_cast<float>(h) : 1.0f;
        return render::multiply(render::perspective(1.4f, aspect, 4.0f, 65536.0f), render::unreal_view(eye, yaw, pitch));
    }
};

struct Uploaded {
    std::vector<render::MeshId> meshes;
    std::vector<render::TextureId> textures;
};

Uploaded upload(Renderer& r, const scene::Scene& s) {
    Uploaded u;
    for (const auto& t : s.textures) u.textures.push_back(r.add_texture(t.image.rgba, t.image.width, t.image.height));
    for (const auto& m : s.meshes) u.meshes.push_back(r.add_mesh(m.vertices, m.indices));
    return u;
}

void queue(Renderer& r, const scene::Scene& s, const Uploaded& u) {
    // Opaque first, then everything with holes or transparency.
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& d : s.draws) {
            const auto& m = s.meshes[d.mesh];
            if (m.blend == unreal::BlendMode::Modulated) continue;  // decals and shadows: not yet
            if ((m.blend == unreal::BlendMode::Opaque) != (pass == 0)) continue;
            const render::TextureId tex = m.texture >= 0 ? u.textures[static_cast<std::size_t>(m.texture)] : r.white_texture();
            r.draw(u.meshes[d.mesh], tex, d.transform);
        }
    }
}

// A checkerboard floor and a few coloured posts, in Unreal units.
scene::Scene test_scene() {
    scene::Scene s;
    unreal::RgbaImage checker;
    checker.width = checker.height = 64;
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            const std::uint8_t c = ((x / 8 + y / 8) % 2) ? 230 : 60;
            checker.rgba.insert(checker.rgba.end(), {c, c, c, 255});
        }
    s.textures.push_back({"checker", checker});
    scene::SceneMesh floor;
    floor.texture = 0;
    const float e = 2048;
    for (auto [x, y] : {std::pair{-e, -e}, {e, -e}, {e, e}, {-e, e}})
        floor.vertices.push_back({{x, y, 0}, {x / 512, y / 512}, {255, 255, 255, 255}});
    floor.indices = {0, 1, 2, 0, 2, 3};
    s.meshes.push_back(floor);
    s.draws.push_back({0, Mat4{}});
    scene::SceneMesh cube;
    for (int i = 0; i < 8; ++i)
        cube.vertices.push_back({{(i & 1) ? 1.f : -1.f, (i & 2) ? 1.f : -1.f, (i & 4) ? 2.f : 0.f},
                                 {0, 0},
                                 {static_cast<std::uint8_t>(i & 1 ? 255 : 40), static_cast<std::uint8_t>(i & 2 ? 255 : 40),
                                  static_cast<std::uint8_t>(i & 4 ? 255 : 40), 255}});
    cube.indices = {0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3};
    s.meshes.push_back(cube);
    // Five posts across the view; the one at +Y (Unreal's right) is twice as tall,
    // so a screenshot shows whether left and right come out the right way round.
    for (int i = 0; i < 5; ++i)
        s.draws.push_back({1, render::unreal_transform({600.f, static_cast<float>(i - 2) * 300.f, 0},
                                                       {0, 0.3f * static_cast<float>(i), 0},
                                                       {60, 60, i == 4 ? 240.f : 120.f})});
    s.start = {-400, 0, 200};
    return s;
}

int screenshot(const scene::Scene& s, const fs::path& out, int w, int h) {
    std::string error;
    auto r = Renderer::create_offscreen(w, h, error);
    if (!r) {
        std::fprintf(stderr, "lapifors fly: %s\n", error.c_str());
        return kNoGpu;
    }
    std::printf("renderer:  %s\n", r->driver().c_str());
    const Uploaded u = upload(*r, s);
    Camera cam{s.start, s.start_yaw, -0.15f};
    cam.eye[2] += 60;  // eye height above the start point
    queue(*r, s, u);
    if (!r->render_frame(cam.view_projection(w, h), kSky, error)) {
        std::fprintf(stderr, "lapifors fly: cannot render: %s\n", error.c_str());
        return 1;
    }
    auto pixels = r->read_pixels(w, h, error);
    if (pixels.empty() || !write_png(out, pixels, w, h)) {
        std::fprintf(stderr, "lapifors fly: cannot save %s: %s\n", path_to_utf8(out).c_str(), error.c_str());
        return 1;
    }
    return 0;
}

int fly(const scene::Scene& s, const std::string& title) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "lapifors fly: cannot start video: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow(title.c_str(), 1280, 800, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        std::fprintf(stderr, "lapifors fly: cannot open a window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    int result = 0;
    {
        std::string error;
        auto r = Renderer::create_for_window(window, error);
        if (!r) {
            std::fprintf(stderr, "lapifors fly: %s\n", error.c_str());
            SDL_DestroyWindow(window);
            SDL_Quit();
            return kNoGpu;
        }
        std::printf("renderer:  %s\n", r->driver().c_str());
        const Uploaded u = upload(*r, s);
        Camera cam{s.start, s.start_yaw, 0};
        cam.eye[2] += 60;
        SDL_SetWindowRelativeMouseMode(window, true);
        Uint64 last = SDL_GetTicksNS();
        bool running = true;
        while (running) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_EVENT_QUIT) running = false;
                if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE) running = false;
                if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                    cam.yaw += ev.motion.xrel * 0.0025f;
                    cam.pitch = std::clamp(cam.pitch - ev.motion.yrel * 0.0025f, -1.5f, 1.5f);
                }
            }
            const Uint64 now = SDL_GetTicksNS();
            const float dt = std::min(static_cast<float>(now - last) / 1e9f, 0.1f);
            last = now;
            const bool* keys = SDL_GetKeyboardState(nullptr);
            const float speed = (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT] ? 2400.0f : 600.0f) * dt;
            const float fx = std::cos(cam.pitch) * std::cos(cam.yaw), fy = std::cos(cam.pitch) * std::sin(cam.yaw);
            const float fz = std::sin(cam.pitch);
            const float rx = -std::sin(cam.yaw), ry = std::cos(cam.yaw);
            const float fwd = static_cast<float>(keys[SDL_SCANCODE_W]) - static_cast<float>(keys[SDL_SCANCODE_S]);
            const float side = static_cast<float>(keys[SDL_SCANCODE_D]) - static_cast<float>(keys[SDL_SCANCODE_A]);
            const float up = static_cast<float>(keys[SDL_SCANCODE_SPACE]) - static_cast<float>(keys[SDL_SCANCODE_C]);
            cam.eye[0] += (fx * fwd + rx * side) * speed;
            cam.eye[1] += (fy * fwd + ry * side) * speed;
            cam.eye[2] += (fz * fwd + up) * speed;
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            queue(*r, s, u);
            if (!r->render_frame(cam.view_projection(w, h), kSky, error)) {
                std::fprintf(stderr, "lapifors fly: %s\n", error.c_str());
                result = 1;
                break;
            }
        }
    }
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}

}  // namespace

int run_fly(std::span<char*> args) {
    std::string file;
    fs::path shot;
    bool test = false;
    int w = 1280, h = 800;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if ((a == "--screenshot" || a == "--test") && i + 1 < args.size()) {
            test = a == "--test";
            shot = path_from_utf8(args[++i]);
        } else if (a == "--size" && i + 1 < args.size()) {
            if (std::sscanf(args[++i], "%dx%d", &w, &h) != 2 || w < 16 || h < 16 || w > 8192 || h > 8192) return usage();
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return usage();
        }
    }
    if (test == !file.empty()) return usage();
    if (!shot.empty() && is_inside_lapifors_repo(shot.parent_path().empty() ? fs::current_path() : shot.parent_path())) {
        std::fprintf(stderr, "lapifors fly: refusing to write a screenshot inside the Lapifors source folder\n");
        return 1;
    }
    if (test) return screenshot(test_scene(), shot, w, h);

    std::string error;
    auto s = scene::build_level_scene(path_from_utf8(file), error);
    if (!s) {
        std::fprintf(stderr, "lapifors fly: %s: %s\n", file.c_str(), error.c_str());
        return 1;
    }
    std::printf("scene:     %zu BSP triangles, %zu static mesh actors (%zu triangles), %zu terrains, %zu textures\n",
                s->stats.bsp_triangles, s->stats.static_mesh_actors, s->stats.static_mesh_triangles, s->stats.terrains,
                s->textures.size());
    if (s->stats.missing_materials) std::printf("materials: %zu could not be loaded\n", s->stats.missing_materials);
    if (!shot.empty()) return screenshot(*s, shot, w, h);
    return fly(*s, "Lapifors - " + path_to_utf8(path_from_utf8(file).stem()));
}

}  // namespace lapifors
