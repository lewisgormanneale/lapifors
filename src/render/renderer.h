#pragma once

// A small 3D renderer on SDL_GPU (Metal on macOS, Vulkan elsewhere for now):
// textured, tinted triangle meshes with a depth buffer, drawn to a window or to
// an offscreen image that can be read back (for screenshots and tests).

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "render/types.h"

struct SDL_Window;

namespace lapifors::render {

using TextureId = std::uint32_t;
using MeshId = std::uint32_t;

class Renderer {
public:
    // Renders into `window`.
    static std::unique_ptr<Renderer> create_for_window(SDL_Window* window, std::string& error);
    // Renders into an offscreen image of the given size.
    static std::unique_ptr<Renderer> create_offscreen(int width, int height, std::string& error);
    ~Renderer();

    std::string driver() const;
    // Window only: wait for the display's refresh before showing a frame
    // (the original's UseVSync, on by default), or show frames at once.
    // Returns false if the GPU cannot present without waiting.
    bool set_vsync(bool on);
    // Anisotropic filtering of the world's textures: 1 (off, as the original's
    // LevelOfAnisotropy=1) up to 16.
    bool set_anisotropy(int level);
    // Multisample anti-aliasing: 1 (off, as the original), 2, 4 or 8 samples a
    // pixel. Takes the most the GPU supports up to `samples`; returns that.
    int set_msaa(int samples);

    // RGBA8 pixels; mipmaps are generated unless `mipmaps` is false.
    TextureId add_texture(std::span<const std::uint8_t> rgba, int width, int height, bool mipmaps = true);
    // Replaces a texture's pixels (same size; for textures made without mipmaps).
    bool update_texture(TextureId texture, std::span<const std::uint8_t> rgba, int width, int height);
    // A white 1x1 texture, for untextured geometry.
    TextureId white_texture() const { return white_; }
    MeshId add_mesh(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices);
    // Replaces a mesh's vertices (the same number of them), e.g. a posed skeletal mesh.
    bool update_mesh(MeshId mesh, std::span<const Vertex> vertices);

    // Queues a draw for the next frame. Blended styles are drawn after the
    // rest, in the order queued, and leave the depth buffer as it is.
    void draw(MeshId mesh, TextureId texture, const Mat4& model, Blend blend = Blend::Opaque);
    // Queues 2D triangles, drawn over the 3D scene in the order queued. The 2D
    // layer is `width` x `height` units stretched over the whole frame.
    void set_2d_size(float width, float height);
    void draw_2d(std::span<const Vertex2D> triangles, TextureId texture, Blend blend);
    // Linear distance fog for the world (Unreal zones' DistanceFog), measured
    // from `eye`; off until set.
    struct Fog {
        bool enabled = false;
        std::array<float, 3> colour{};  // 0..1
        float start = 0, end = 0;
    };
    void set_fog(const std::array<float, 3>& eye, const Fog& fog);
    // A sky for the next frame (Unreal's sky zones): draws queued with
    // draw_sky are drawn first, seen with this view-projection from `eye`
    // with this fog, and everything else is drawn in front of them.
    void set_sky(const Mat4& view_projection, const std::array<float, 3>& eye, const Fog& fog);
    void draw_sky(MeshId mesh, TextureId texture, const Mat4& model, Blend blend = Blend::Opaque);
    // Draws everything queued and presents it (or keeps it, offscreen).
    bool render_frame(const Mat4& view_projection, const std::array<float, 4>& clear_colour, std::string& error);
    // Offscreen only: the last frame as RGBA8 rows, top row first.
    std::vector<std::uint8_t> read_pixels(int& width, int& height, std::string& error);

    struct Impl;

private:
    explicit Renderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    TextureId white_ = 0;
};

}  // namespace lapifors::render
