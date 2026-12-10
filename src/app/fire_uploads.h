#pragma once

// Keeps the GPU copies of fire textures (see unreal/fire_texture.h) showing
// their latest frame: every upload of an image that is a fire texture's
// frame is noted here, and refresh() sends each new frame.

#include <cstdint>
#include <memory>
#include <vector>

#include "render/renderer.h"
#include "unreal/fire_texture.h"
#include "unreal/material.h"

namespace lapifors {

class FireUploads {
public:
    // Notes `id` as showing `img` if it is a fire texture's frame.
    void add(const unreal::RgbaImage& img, render::TextureId id) {
        if (!img.fire) return;
        entries_.push_back({img.fire, id, img.opaque, img.fire->serial()});
    }
    void clear() { entries_.clear(); }
    void refresh(render::Renderer& r) {
        for (auto& e : entries_) {
            if (e.fire->serial() == e.serial) continue;
            e.serial = e.fire->serial();
            pixels_ = e.fire->rgba();
            if (e.opaque)
                for (std::size_t i = 3; i < pixels_.size(); i += 4) pixels_[i] = 255;
            r.update_texture(e.id, pixels_, e.fire->width(), e.fire->height());
        }
    }

private:
    struct Entry {
        std::shared_ptr<unreal::FireTexture> fire;
        render::TextureId id;
        bool opaque;
        std::uint64_t serial;
    };
    std::vector<Entry> entries_;
    std::vector<std::uint8_t> pixels_;
};

}  // namespace lapifors
