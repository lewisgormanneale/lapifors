#pragma once

// The 2D drawing that scripts do through Engine.Canvas (HUD, console, menus):
// Canvas natives record textured rectangles and text into a DrawList, which a
// renderer (the GPU one, or the software one for tests) turns into pixels.

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "unreal/font.h"
#include "unreal/material.h"
#include "vm/runtime.h"

namespace lapifors::vm {

// Canvas styles (Actor.ERenderStyle).
enum DrawStyle : std::uint8_t {
    kStyleNone, kStyleNormal, kStyleMasked, kStyleTranslucent, kStyleModulated, kStyleAlpha,
    kStyleAdditive, kStyleSubtractive, kStyleParticle, kStyleAlphaZ
};

struct DrawItem {
    Object* material = nullptr;  // Texture or other material; nullptr fills with the colour
    // Pixels made by the engine (a movie frame) instead of a material; valid
    // until the next tick. u, v, ul, vl are in its pixels.
    const unreal::RgbaImage* image = nullptr;
    std::uint64_t image_version = 0;  // changes when the image's pixels do
    float x = 0, y = 0, w = 0, h = 0;      // screen pixels
    float u = 0, v = 0, ul = 0, vl = 0;    // texels of the material's base texture
    std::array<std::uint8_t, 4> color{255, 255, 255, 255};  // RGBA
    std::uint8_t style = kStyleNormal;
};

// A line of text a frame drew: its glyphs are items [first, end) of the list.
struct DrawnText {
    std::string text;
    float x = 0, y = 0, w = 0, h = 0;
    std::size_t first = 0, end = 0;
};

struct DrawList {
    int width = 0, height = 0;
    std::vector<DrawItem> items;
    std::vector<DrawnText> texts;
    // Whether a later opaque or alpha tile (not text) covers the middle of a
    // text: what a player would not see. For tests.
    bool covered(const DrawnText& t) const {
        const float cx = t.x + t.w / 2, cy = t.y + t.h / 2;
        for (std::size_t i = t.end; i < items.size(); ++i) {
            const DrawItem& d = items[i];
            bool glyph = false;
            for (const DrawnText& o : texts) glyph = glyph || (i >= o.first && i < o.end);
            if (glyph || d.color[3] < 128) continue;
            if (d.style != kStyleNormal && d.style != kStyleMasked && d.style != kStyleAlpha) continue;
            if (cx >= d.x && cx < d.x + d.w && cy >= d.y && cy < d.y + d.h) return true;
        }
        return false;
    }
};

struct Rgba {
    std::uint8_t r = 255, g = 255, b = 255, a = 255;
};

// Fonts, texture sizes and the frame being drawn. One per Runtime (rt.canvas).
class CanvasSystem {
public:
    explicit CanvasSystem(Runtime& rt);

    // Starts a frame: `canvas` is the Engine.Canvas object scripts draw with.
    void begin(Object* canvas, int width, int height, DrawList& out);
    void end();
    Object* canvas() const { return canvas_; }
    DrawList* target() const { return target_; }
    int width() const { return width_; }
    int height() const { return height_; }

    // A texture's (or material's base texture's) size in texels.
    std::array<float, 2> texture_size(Object* material);

    // Text, in UTF-8. Width and height of one line (no wrapping).
    std::array<float, 2> measure(Object* font, std::string_view text);
    // Splits text into lines no wider than `width` (at spaces where possible).
    std::vector<std::string> wrap(Object* font, std::string_view text, float width);
    // Draws one line with its top-left at (x, y), clipped to [clip_x0, clip_x1).
    float draw_text(Object* font, std::string_view text, float x, float y, Rgba color, std::uint8_t style,
                    float clip_x0 = -1e9f, float clip_x1 = 1e9f);
    // A textured rectangle (u/v in texels), optionally clipped to a box.
    void draw_tile(Object* material, float x, float y, float w, float h, float u, float v, float ul, float vl,
                   Rgba color, std::uint8_t style);
    void draw_tile_clipped(Object* material, float x, float y, float w, float h, float u, float v, float ul, float vl,
                           Rgba color, std::uint8_t style, float cx0, float cy0, float cx1, float cy1);
    // Stretches a texture to w x h keeping its corners unscaled (window frames, buttons).
    void draw_tile_stretched(Object* material, float x, float y, float w, float h, Rgba color, std::uint8_t style);

    // The canvas object's DrawColor as RGBA.
    Rgba draw_color();
    // Reads or writes a Color struct value.
    Rgba color_of(const Value& c);
    Value make_color(Rgba c);

private:
    struct LoadedFont {
        unreal::Font font;
        std::vector<Object*> textures;
    };
    const LoadedFont* font(Object* font_object);

    Runtime& rt_;
    Object* canvas_ = nullptr;
    DrawList* target_ = nullptr;
    int width_ = 0, height_ = 0;
    std::map<Object*, std::unique_ptr<LoadedFont>> fonts_;
    std::map<Object*, std::array<float, 2>> sizes_;
    int color_slots_[4] = {-1, -1, -1, -1};  // R, G, B, A within Color
};

// Engine.Canvas natives (StrLen, DrawText, DrawTile, ...), drawing through rt.canvas.
void register_canvas_natives(Runtime& rt);

}  // namespace lapifors::vm
