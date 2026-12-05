// `lapifors view`: a window for browsing a package's textures.
//
// Left/Right: previous/next texture   Up/Down: zoom   B: background   Esc: quit

#include "app/commands.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>
#include <miniz.h>

#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/package.h"
#include "unreal/texture.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using namespace unreal;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors view <package> [--name TEXTURE]\n"
                 "\n"
                 "Opens a window showing the package's textures.\n"
                 "  Left/Right  previous/next texture\n"
                 "  Up/Down     zoom in/out\n"
                 "  B           switch background (checkerboard, black, white)\n"
                 "  Esc         quit\n"
                 "\n"
                 "For automated checks: --screenshot FILE renders one frame to a PNG and exits\n"
                 "(the file must be outside the Lapifors source folder).\n");
    return 1;
}

struct Entry {
    ObjectRef ref = 0;
    std::string name;
};

struct Loaded {
    std::string title;
    int width = 0, height = 0;
    SDL_Texture* texture = nullptr;  // owned
    std::string error;
};

class Viewer {
public:
    Viewer(const Package& pkg, fs::path package_path) : pkg_(pkg), root_(fs::absolute(package_path).parent_path().parent_path()) {
        for (std::size_t i = 0; i < pkg.exports().size(); ++i) {
            if (pkg.export_class(pkg.exports()[i]) == "Texture")
                entries_.push_back({static_cast<ObjectRef>(i + 1), pkg.object_path(static_cast<ObjectRef>(i + 1))});
        }
    }
    ~Viewer() { unload(); }

    const std::vector<Entry>& entries() const { return entries_; }

    void select(SDL_Renderer* r, std::size_t index) {
        unload();
        index_ = index;
        const Entry& e = entries_[index];
        current_.title = e.name;
        std::string error;
        auto tex = read_texture(pkg_, e.ref, error);
        if (!tex) {
            current_.error = error;
            return;
        }
        std::optional<std::vector<std::uint8_t>> palette;
        if (tex->format == TextureFormat::P8) {
            palette = load_palette(*tex, error);
            if (!palette) {
                current_.error = error;
                return;
            }
        }
        std::size_t level = first_available_mip(*tex);
        auto rgba = decode_rgba(*tex, level, palette ? &*palette : nullptr, error);
        if (!rgba) {
            current_.error = error;
            return;
        }
        const auto& m = tex->mips[level];
        current_.width = m.width;
        current_.height = m.height;
        current_.title += std::string("  ") + texture_format_name(tex->format) + "  " +
                          std::to_string(m.width) + "x" + std::to_string(m.height);
        current_.texture = SDL_CreateTexture(r, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                             m.width, m.height);
        if (!current_.texture) {
            current_.error = SDL_GetError();
            return;
        }
        SDL_UpdateTexture(current_.texture, nullptr, rgba->data(), m.width * 4);
        SDL_SetTextureBlendMode(current_.texture, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(current_.texture, SDL_SCALEMODE_NEAREST);
    }

    void draw(SDL_Renderer* r, int background, float zoom) {
        int w = 0, h = 0;
        SDL_GetCurrentRenderOutputSize(r, &w, &h);
        // Background
        if (background == 0) {
            const int cell = 16;
            for (int y = 0; y < h; y += cell) {
                for (int x = 0; x < w; x += cell) {
                    bool dark = ((x / cell) + (y / cell)) % 2 == 0;
                    SDL_SetRenderDrawColor(r, dark ? 60 : 90, dark ? 60 : 90, dark ? 60 : 90, 255);
                    SDL_FRect cellr{float(x), float(y), float(cell), float(cell)};
                    SDL_RenderFillRect(r, &cellr);
                }
            }
        } else {
            Uint8 v = background == 1 ? 0 : 255;
            SDL_SetRenderDrawColor(r, v, v, v, 255);
            SDL_RenderClear(r);
        }
        // Texture, centred
        if (current_.texture) {
            float tw = current_.width * zoom, th = current_.height * zoom;
            SDL_FRect dst{(w - tw) / 2, (h - th) / 2 + 12, tw, th};
            SDL_RenderTexture(r, current_.texture, nullptr, &dst);
        }
        // Caption
        SDL_SetRenderDrawColor(r, 0, 0, 0, 200);
        SDL_FRect bar{0, 0, float(w), 24};
        SDL_RenderFillRect(r, &bar);
        SDL_SetRenderDrawColor(r, 255, 255, 255, 255);
        std::string caption = std::to_string(index_ + 1) + "/" + std::to_string(entries_.size()) +
                              "  " + current_.title;
        if (!current_.error.empty()) caption += "  (" + current_.error + ")";
        SDL_RenderDebugText(r, 8, 8, caption.c_str());
    }

    std::size_t index() const { return index_; }

    // Largest power-of-two zoom (1/8 to 16) at which the texture fits the window.
    float fit_zoom(SDL_Renderer* r) const {
        int w = 0, h = 0;
        SDL_GetCurrentRenderOutputSize(r, &w, &h);
        if (current_.width <= 0 || current_.height <= 0) return 1.0f;
        float zoom = 16.0f;
        while (zoom > 0.125f && (current_.width * zoom > w - 16 || current_.height * zoom > h - 40)) zoom /= 2;
        return zoom;
    }

private:
    void unload() {
        if (current_.texture) SDL_DestroyTexture(current_.texture);
        current_ = {};
    }

    std::optional<std::vector<std::uint8_t>> load_palette(const TextureInfo& tex, std::string& error) {
        if (tex.palette >= 0) return read_palette(pkg_, tex.palette, error);
        std::string path = pkg_.object_path(tex.palette);
        std::string package = path.substr(0, path.find('.'));
        std::string object = path.substr(path.rfind('.') + 1);
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(root_, ec); it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file() || !iequals(path_to_utf8(it->path().stem()), package)) continue;
            auto other = Package::open(it->path(), error);
            if (!other) return std::nullopt;
            ObjectRef ref = other->find_export(object, "Palette");
            if (!ref) break;
            return read_palette(*other, ref, error);
        }
        error = "palette " + path + " not found";
        return std::nullopt;
    }

    const Package& pkg_;
    fs::path root_;
    std::vector<Entry> entries_;
    std::size_t index_ = 0;
    Loaded current_;
};

bool save_screenshot(SDL_Renderer* r, const fs::path& path) {
    SDL_Surface* shot = SDL_RenderReadPixels(r, nullptr);
    if (!shot) return false;
    SDL_Surface* rgba = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_ABGR8888);
    SDL_DestroySurface(shot);
    if (!rgba) return false;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(rgba->w) * rgba->h * 4);
    for (int y = 0; y < rgba->h; ++y) {
        std::memcpy(&pixels[static_cast<std::size_t>(y) * rgba->w * 4],
                    static_cast<std::uint8_t*>(rgba->pixels) + static_cast<std::ptrdiff_t>(y) * rgba->pitch,
                    static_cast<std::size_t>(rgba->w) * 4);
    }
    std::size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(pixels.data(), rgba->w, rgba->h, 4, &len);
    SDL_DestroySurface(rgba);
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

}  // namespace

int run_view(std::span<char*> args) {
    std::string file, only;
    fs::path screenshot;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (a == "--name" && i + 1 < args.size()) {
            only = args[++i];
        } else if (a == "--screenshot" && i + 1 < args.size()) {
            screenshot = path_from_utf8(args[++i]);
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return usage();
        }
    }
    if (file.empty()) return usage();
    if (!screenshot.empty() && is_inside_lapifors_repo(screenshot.parent_path().empty() ? fs::current_path() : screenshot.parent_path())) {
        std::fprintf(stderr, "lapifors view: refusing to write a screenshot inside the Lapifors source folder\n");
        return 1;
    }

    std::string error;
    fs::path path = path_from_utf8(file);
    auto pkg = Package::open(path, error);
    if (!pkg) {
        std::fprintf(stderr, "lapifors view: %s: %s\n", file.c_str(), error.c_str());
        return 1;
    }
    Viewer viewer(*pkg, path);
    if (viewer.entries().empty()) {
        std::fprintf(stderr, "lapifors view: %s has no textures\n", file.c_str());
        return 1;
    }
    std::size_t start = 0;
    if (!only.empty()) {
        auto it = std::find_if(viewer.entries().begin(), viewer.entries().end(), [&](const Entry& e) {
            return iequals(e.name, only) || iequals(pkg->object_name(e.ref), only);
        });
        if (it == viewer.entries().end()) {
            std::fprintf(stderr, "lapifors view: no texture named %s\n", only.c_str());
            return 1;
        }
        start = static_cast<std::size_t>(it - viewer.entries().begin());
    }

    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Surface* canvas = nullptr;
    if (!screenshot.empty()) {
        // Headless: draw with the software renderer into a surface, no window needed.
        canvas = SDL_CreateSurface(1024, 768, SDL_PIXELFORMAT_ABGR8888);
        renderer = canvas ? SDL_CreateSoftwareRenderer(canvas) : nullptr;
        if (!renderer) {
            std::fprintf(stderr, "lapifors view: cannot create a renderer: %s\n", SDL_GetError());
            if (canvas) SDL_DestroySurface(canvas);
            return 1;
        }
    } else {
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            std::fprintf(stderr, "lapifors view: cannot start video: %s\n", SDL_GetError());
            return 1;
        }
        if (!SDL_CreateWindowAndRenderer("Lapifors", 1024, 768,
                                         SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &window,
                                         &renderer)) {
            std::fprintf(stderr, "lapifors view: cannot open a window: %s\n", SDL_GetError());
            SDL_Quit();
            return 1;
        }
    }
    if (window) SDL_SetRenderVSync(renderer, 1);

    int result = 0;
    viewer.select(renderer, start);
    float zoom = viewer.fit_zoom(renderer);
    int background = 0;
    if (!screenshot.empty()) {
        viewer.draw(renderer, background, zoom);
        if (!save_screenshot(renderer, screenshot)) {
            std::fprintf(stderr, "lapifors view: screenshot failed: %s\n", SDL_GetError());
            result = 1;
        }
    } else {
        bool running = true;
        while (running) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_EVENT_QUIT) running = false;
                if (ev.type != SDL_EVENT_KEY_DOWN) continue;
                std::size_t n = viewer.entries().size();
                switch (ev.key.key) {
                    case SDLK_ESCAPE: running = false; break;
                    case SDLK_RIGHT:
                        viewer.select(renderer, (viewer.index() + 1) % n);
                        zoom = viewer.fit_zoom(renderer);
                        break;
                    case SDLK_LEFT:
                        viewer.select(renderer, (viewer.index() + n - 1) % n);
                        zoom = viewer.fit_zoom(renderer);
                        break;
                    case SDLK_UP: zoom = std::min(zoom * 2, 16.0f); break;
                    case SDLK_DOWN: zoom = std::max(zoom / 2, 0.125f); break;
                    case SDLK_B: background = (background + 1) % 3; break;
                    default: break;
                }
            }
            viewer.draw(renderer, background, zoom);
            SDL_RenderPresent(renderer);
        }
    }
    SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    if (canvas) SDL_DestroySurface(canvas);
    SDL_Quit();
    return result;
}

}  // namespace lapifors
