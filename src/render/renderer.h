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

    // RGBA8 pixels; mipmaps are generated.
    TextureId add_texture(std::span<const std::uint8_t> rgba, int width, int height);
    // A white 1x1 texture, for untextured geometry.
    TextureId white_texture() const { return white_; }
    MeshId add_mesh(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices);

    // Queues a draw for the next frame.
    void draw(MeshId mesh, TextureId texture, const Mat4& model);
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
