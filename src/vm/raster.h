#pragma once

// Draws a DrawList on the CPU: for screenshots and tests where there is no GPU.

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "unreal/material.h"
#include "vm/canvas.h"

namespace lapifors::vm {

class SoftwareCanvas {
public:
    explicit SoftwareCanvas(Runtime& rt) : rt_(rt) {}
    // RGBA pixels, top row first, starting from `clear`.
    std::vector<std::uint8_t> draw(const DrawList& list, Rgba clear = Rgba{0, 0, 0, 255});

private:
    const unreal::RgbaImage* image(Object* material);
    Runtime& rt_;
    std::map<Object*, std::optional<unreal::RgbaImage>> images_;
};

}  // namespace lapifors::vm
