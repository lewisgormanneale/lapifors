#pragma once

// A small CPU rasterizer for textured triangles with a depth buffer and the
// same alpha test as the GPU world shader. A testing aid: it lets `lapifors
// vm` save a picture of the 3D world on machines with no GPU.

#include <cstdint>
#include <span>
#include <vector>

#include "render/types.h"
#include "unreal/material.h"

namespace lapifors::scene {

class SoftRaster {
public:
    SoftRaster(int width, int height, const std::array<std::uint8_t, 3>& clear);
    // Draws `indices` (triangles) of `vertices`, placed by `mvp` (clip space);
    // `texture` may be null for white.
    // `blend` works as the GPU's does: blended styles test depth but leave it.
    void draw(std::span<const render::Vertex> vertices, std::span<const std::uint32_t> indices,
              const unreal::RgbaImage* texture, const render::Mat4& mvp, render::Blend blend = render::Blend::Opaque);
    // Forgets depth, so that what is drawn next covers what is there (the sky).
    void clear_depth();
    const std::vector<std::uint8_t>& rgba() const { return rgba_; }
    int width() const { return w_; }
    int height() const { return h_; }

private:
    int w_, h_;
    std::vector<std::uint8_t> rgba_;
    std::vector<float> depth_;
};

}  // namespace lapifors::scene
