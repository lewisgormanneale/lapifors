#include "vm/canvas.h"

#include <algorithm>
#include <cmath>

#include "platform/text.h"
#include "unreal/material.h"

namespace lapifors::vm {

namespace {

// Next code point of UTF-8 text (invalid bytes read as Latin-1).
char32_t next_char(std::string_view s, std::size_t& i) {
    const auto b = static_cast<unsigned char>(s[i]);
    const int extra = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0;
    if (extra == 0 || i + static_cast<std::size_t>(extra) >= s.size()) {
        ++i;
        return b;
    }
    char32_t c = b & (0x3F >> extra);
    for (int k = 1; k <= extra; ++k) {
        const auto x = static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]);
        if ((x & 0xC0) != 0x80) {
            ++i;
            return b;
        }
        c = (c << 6) | (x & 0x3F);
    }
    i += static_cast<std::size_t>(extra) + 1;
    return c;
}

}  // namespace

CanvasSystem::CanvasSystem(Runtime& rt) : rt_(rt) {}

void CanvasSystem::begin(Object* canvas, int width, int height, DrawList& out) {
    canvas_ = canvas;
    target_ = &out;
    width_ = width;
    height_ = height;
    out.width = width;
    out.height = height;
    out.items.clear();
    out.texts.clear();
    if (!canvas) return;
    rt_.prop(canvas, "SizeX") = Value::integer(width);
    rt_.prop(canvas, "SizeY") = Value::integer(height);
    rt_.call(canvas, "Reset", {});
    rt_.prop(canvas, "ClipX") = Value::flt(static_cast<float>(width));
    rt_.prop(canvas, "ClipY") = Value::flt(static_cast<float>(height));
    // The engine loads the canvas's stock fonts by name.
    for (const char* which : {"Tiny", "Small", "Med"}) {
        Value& f = rt_.prop(canvas, std::string(which) + "Font");
        if (!f.o) {
            const std::string name = rt_.prop(canvas, std::string(which) + "FontName").s;
            if (!name.empty()) f = Value::object(rt_.load_object(name, rt_.find_class("Engine", "Font")));
        }
    }
    if (!rt_.prop(canvas, "Font").o) rt_.prop(canvas, "Font") = rt_.prop(canvas, "SmallFont");
}

void CanvasSystem::end() {
    canvas_ = nullptr;
    target_ = nullptr;
}

std::array<float, 2> CanvasSystem::texture_size(Object* material) {
    if (!material) return {0, 0};
    if (auto it = sizes_.find(material); it != sizes_.end()) return it->second;
    std::array<float, 2> size{0, 0};
    Object* tex = material;
    if (material->cls && !material->cls->find_property(intern("USize")) && material->source) {
        std::string error;
        if (auto m = unreal::resolve_material(rt_.packages(), *material->source.pkg, material->source.ref, error))
            if (m->texture) tex = rt_.object_for(*m->texture.pkg, m->texture.ref);
    }
    if (tex && tex->cls && tex->cls->find_property(intern("USize")))
        size = {static_cast<float>(rt_.prop(tex, "USize").i), static_cast<float>(rt_.prop(tex, "VSize").i)};
    sizes_[material] = size;
    return size;
}

const CanvasSystem::LoadedFont* CanvasSystem::font(Object* font_object) {
    if (!font_object || !font_object->source) return nullptr;
    auto& slot = fonts_[font_object];
    if (!slot) {
        std::string error;
        auto f = unreal::read_font(*font_object->source.pkg, font_object->source.ref, error);
        if (!f) {
            if (rt_.log) rt_.log("font " + name_text(font_object->name) + ": " + error);
            slot = std::make_unique<LoadedFont>();
            return slot.get();
        }
        slot = std::make_unique<LoadedFont>();
        slot->font = std::move(*f);
        for (auto ref : slot->font.textures) slot->textures.push_back(rt_.object_for(*font_object->source.pkg, ref));
    }
    return slot->font.characters.empty() ? nullptr : slot.get();
}

std::array<float, 2> CanvasSystem::measure(Object* font_object, std::string_view text) {
    const LoadedFont* f = font(font_object);
    if (!f) return {static_cast<float>(text.size()) * 8.0f, 12.0f};
    float w = 0, h = 0;
    std::size_t i = 0;
    bool first = true;
    while (i < text.size()) {
        const char32_t c = next_char(text, i);
        const unreal::FontCharacter* g = f->font.find(c);
        if (!g) continue;
        if (!first) w += static_cast<float>(f->font.kerning);
        first = false;
        w += static_cast<float>(g->width);
        h = std::max(h, static_cast<float>(g->height));
    }
    if (h == 0)
        if (const unreal::FontCharacter* g = f->font.find('A')) h = static_cast<float>(g->height);
    return {w, h};
}

std::vector<std::string> CanvasSystem::wrap(Object* font_object, std::string_view text, float width) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        // Hard line breaks first.
        std::size_t nl = text.find('\n', start);
        std::string_view para = text.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
        if (!para.empty() && para.back() == '\r') para.remove_suffix(1);
        std::string line;
        std::size_t p = 0;
        while (p < para.size()) {
            std::size_t sp = para.find(' ', p);
            std::string_view word = para.substr(p, sp == std::string_view::npos ? std::string_view::npos : sp - p);
            std::string candidate = line.empty() ? std::string(word) : line + " " + std::string(word);
            if (!line.empty() && measure(font_object, candidate)[0] > width) {
                lines.push_back(line);
                line = std::string(word);
            } else {
                line = std::move(candidate);
            }
            if (sp == std::string_view::npos) break;
            p = sp + 1;
        }
        lines.push_back(line);
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return lines;
}

float CanvasSystem::draw_text(Object* font_object, std::string_view text, float x, float y, Rgba color,
                              std::uint8_t style, float clip_x0, float clip_x1) {
    const LoadedFont* f = font(font_object);
    if (!f || !target_) return 0;
    float pen = x;
    std::size_t i = 0;
    bool first = true;
    const std::size_t first_item = target_->items.size();
    float line_h = 0;
    while (i < text.size()) {
        const char32_t c = next_char(text, i);
        const unreal::FontCharacter* g = f->font.find(c);
        if (!g) continue;
        if (!first) pen += static_cast<float>(f->font.kerning);
        first = false;
        const float gw = static_cast<float>(g->width), gh = static_cast<float>(g->height);
        if (g->texture < f->textures.size() && gw > 0 && pen >= clip_x0 && pen + gw <= clip_x1 + 0.5f) {
            // Font pages are drawn with alpha (they are masked or have an alpha channel).
            const std::uint8_t s = (style == kStyleNormal || style == kStyleMasked) ? static_cast<std::uint8_t>(kStyleAlpha) : style;
            draw_tile(f->textures[g->texture], pen, y, gw, gh, static_cast<float>(g->u), static_cast<float>(g->v), gw, gh,
                      color, s);
        }
        pen += gw;
        line_h = std::max(line_h, gh);
    }
    if (target_->items.size() > first_item)
        target_->texts.push_back({std::string(text), x, y, pen - x, line_h, first_item, target_->items.size()});
    return pen - x;
}

void CanvasSystem::draw_tile(Object* material, float x, float y, float w, float h, float u, float v, float ul,
                             float vl, Rgba color, std::uint8_t style) {
    if (!target_ || style == kStyleNone || w == 0 || h == 0) return;
    DrawItem item;
    item.material = material;
    item.x = x;
    item.y = y;
    item.w = w;
    item.h = h;
    item.u = u;
    item.v = v;
    item.ul = ul;
    item.vl = vl;
    item.color = {color.r, color.g, color.b, color.a};
    item.style = style;
    target_->items.push_back(item);
}

void CanvasSystem::draw_tile_clipped(Object* material, float x, float y, float w, float h, float u, float v, float ul,
                                     float vl, Rgba color, std::uint8_t style, float cx0, float cy0, float cx1,
                                     float cy1) {
    if (w <= 0 || h <= 0) return;
    const float x0 = std::max(x, cx0), y0 = std::max(y, cy0);
    const float x1 = std::min(x + w, cx1), y1 = std::min(y + h, cy1);
    if (x1 <= x0 || y1 <= y0) return;
    const float su = ul / w, sv = vl / h;
    draw_tile(material, x0, y0, x1 - x0, y1 - y0, u + (x0 - x) * su, v + (y0 - y) * sv, (x1 - x0) * su, (y1 - y0) * sv,
              color, style);
}

void CanvasSystem::draw_tile_stretched(Object* material, float x, float y, float w, float h, Rgba color,
                                       std::uint8_t style) {
    const auto [tw, th] = texture_size(material);
    if (tw <= 0 || th <= 0) {
        draw_tile(material, x, y, w, h, 0, 0, tw, th, color, style);
        return;
    }
    // Corners keep their size (half the texture, or less if the box is small);
    // edges and middle stretch.
    const float cw = std::min(tw / 2, w / 2), ch = std::min(th / 2, h / 2);
    const float xs[4] = {x, x + cw, x + w - cw, x + w};
    const float ys[4] = {y, y + ch, y + h - ch, y + h};
    const float us[4] = {0, cw, tw - cw, tw};
    const float vs[4] = {0, ch, th - ch, th};
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) {
            const float dw = xs[i + 1] - xs[i], dh = ys[j + 1] - ys[j];
            if (dw <= 0 || dh <= 0) continue;
            draw_tile(material, xs[i], ys[j], dw, dh, us[i], vs[j], us[i + 1] - us[i], vs[j + 1] - vs[j], color, style);
        }
}

Rgba CanvasSystem::color_of(const Value& c) {
    if (color_slots_[0] < 0) {
        // Find R, G, B, A in Core.Color once (it is stored B, G, R, A).
        Class* canvas_class = rt_.find_class("Engine", "Canvas");
        Property* dc = canvas_class ? canvas_class->find_property(intern("DrawColor")) : nullptr;
        if (dc && dc->struct_type) {
            const char* names[4] = {"R", "G", "B", "A"};
            for (int k = 0; k < 4; ++k)
                if (Property* p = dc->struct_type->find_property(intern(names[k]))) color_slots_[k] = p->slot;
        }
        if (color_slots_[0] < 0) color_slots_[0] = 2, color_slots_[1] = 1, color_slots_[2] = 0, color_slots_[3] = 3;
    }
    auto at = [&](int k) -> std::uint8_t {
        const auto s = static_cast<std::size_t>(color_slots_[k]);
        return s < c.elems.size() ? static_cast<std::uint8_t>(c.elems[s].as_int()) : 255;
    };
    return {at(0), at(1), at(2), at(3)};
}

Value CanvasSystem::make_color(Rgba c) {
    color_of(Value());  // resolves the slots
    Value v;
    v.type = ValueType::Struct;
    v.elems.resize(4, Value::byte(0));
    const std::uint8_t parts[4] = {c.r, c.g, c.b, c.a};
    for (int k = 0; k < 4; ++k) v.elems[static_cast<std::size_t>(color_slots_[k])] = Value::byte(parts[k]);
    return v;
}

Rgba CanvasSystem::draw_color() { return color_of(rt_.prop(canvas_, "DrawColor")); }

// ---- Natives ----

void register_canvas_natives(Runtime& rt) {
    using Args = std::vector<Value*>;
    auto reg = [&](const char* name, NativeFn fn) { rt.register_native("Canvas", name, std::move(fn)); };
    auto P = [&rt](Object* c, const char* n) -> Value& { return rt.prop(c, n); };
#define C(name) reg(#name, [&rt, P](Frame & f, Object * self, Args & a, Value & r)
#define USE (void)f, (void)self, (void)a, (void)r, (void)rt, (void)P
    C(StrLen) {
        USE;
        if (!rt.canvas) return;
        const float room = P(self, "ClipX").f - P(self, "CurX").f;
        auto lines = rt.canvas->wrap(P(self, "Font").o, a[0]->s, room > 0 ? room : 1e9f);
        float w = 0, h = 0;
        for (const auto& line : lines) {
            auto [lw, lh] = rt.canvas->measure(P(self, "Font").o, line);
            w = std::max(w, lw);
            h += lh;
        }
        *a[1] = Value::flt(w);
        *a[2] = Value::flt(h);
    });
    C(TextSize) {
        USE;
        if (!rt.canvas) return;
        auto [w, h] = rt.canvas->measure(P(self, "Font").o, a[0]->s);
        *a[1] = Value::flt(w);
        *a[2] = Value::flt(h);
    });
    C(DrawText) {
        USE;
        if (!rt.canvas) return;
        CanvasSystem& cs = *rt.canvas;
        Object* font = P(self, "Font").o;
        const float org_x = P(self, "OrgX").f, org_y = P(self, "OrgY").f, clip_x = P(self, "ClipX").f;
        float cur_x = P(self, "CurX").f, cur_y = P(self, "CurY").f;
        const auto lines = cs.wrap(font, a[0]->s, std::max(1.0f, clip_x - cur_x));
        float last_w = 0, line_h = 0;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            auto [w, h] = cs.measure(font, lines[i]);
            float x = org_x + cur_x;
            if (P(self, "bCenter").as_bool()) x = org_x + (clip_x - w) / 2;
            cs.draw_text(font, lines[i], x, org_y + cur_y, cs.draw_color(), static_cast<std::uint8_t>(P(self, "Style").i));
            last_w = w;
            line_h = h;
            if (i + 1 < lines.size()) cur_y += h;
        }
        P(self, "CurYL") = Value::flt(line_h);
        if (a.size() > 1 && a[1]->as_bool()) {
            P(self, "CurX") = Value::flt(0);
            P(self, "CurY") = Value::flt(cur_y + line_h);
        } else {
            P(self, "CurX") = Value::flt((lines.size() > 1 ? 0 : cur_x) + last_w);
            P(self, "CurY") = Value::flt(cur_y);
        }
    });
    C(DrawTextClipped) {
        USE;
        if (!rt.canvas) return;
        CanvasSystem& cs = *rt.canvas;
        std::string text = a[0]->s;
        if (a.size() > 1 && a[1]->as_bool()) text.erase(std::remove(text.begin(), text.end(), '&'), text.end());
        const float org_x = P(self, "OrgX").f, org_y = P(self, "OrgY").f;
        cs.draw_text(P(self, "Font").o, text, org_x + P(self, "CurX").f, org_y + P(self, "CurY").f, cs.draw_color(),
                     static_cast<std::uint8_t>(P(self, "Style").i), org_x, org_x + P(self, "ClipX").f);
    });
    C(DrawTextJustified) {
        USE;
        if (!rt.canvas) return;
        CanvasSystem& cs = *rt.canvas;
        Object* font = P(self, "Font").o;
        auto [w, h] = cs.measure(font, a[0]->s);
        const float x1 = a[2]->f, y1 = a[3]->f, x2 = a[4]->f, y2 = a[5]->f;
        float x = x1;
        if (a[1]->i == 1) x = (x1 + x2 - w) / 2;
        if (a[1]->i == 2) x = x2 - w;
        const float y = (y1 + y2 - h) / 2;
        const float org_x = P(self, "OrgX").f, org_y = P(self, "OrgY").f;
        cs.draw_text(font, a[0]->s, org_x + x, org_y + y, cs.draw_color(), static_cast<std::uint8_t>(P(self, "Style").i));
    });
    auto advance = [P](Object* self, float xl, float yl) {
        P(self, "CurX") = Value::flt(P(self, "CurX").f + xl);
        P(self, "CurYL") = Value::flt(std::max(P(self, "CurYL").f, yl));
    };
    // As the engine did, a tile with no material draws nothing.
    C(DrawTile) {
        USE;
        if (!rt.canvas || !a[0]->o) return;
        CanvasSystem& cs = *rt.canvas;
        cs.draw_tile(a[0]->o, P(self, "OrgX").f + P(self, "CurX").f, P(self, "OrgY").f + P(self, "CurY").f, a[1]->f,
                     a[2]->f, a[3]->f, a[4]->f, a[5]->f, a[6]->f, cs.draw_color(),
                     static_cast<std::uint8_t>(P(self, "Style").i));
        P(self, "CurX") = Value::flt(P(self, "CurX").f + a[1]->f);
        P(self, "CurYL") = Value::flt(std::max(P(self, "CurYL").f, a[2]->f));
    });
    reg("DrawTileClipped", [&rt, P, advance](Frame&, Object* self, Args& a, Value&) {
        if (!rt.canvas || !a[0]->o) return;
        CanvasSystem& cs = *rt.canvas;
        const float ox = P(self, "OrgX").f, oy = P(self, "OrgY").f;
        cs.draw_tile_clipped(a[0]->o, ox + P(self, "CurX").f, oy + P(self, "CurY").f, a[1]->f, a[2]->f, a[3]->f,
                             a[4]->f, a[5]->f, a[6]->f, cs.draw_color(), static_cast<std::uint8_t>(P(self, "Style").i),
                             ox, oy, ox + P(self, "ClipX").f, oy + P(self, "ClipY").f);
        advance(self, a[1]->f, a[2]->f);
    });
    reg("DrawTileStretched", [&rt, P, advance](Frame&, Object* self, Args& a, Value&) {
        if (!rt.canvas || !a[0]->o) return;
        CanvasSystem& cs = *rt.canvas;
        cs.draw_tile_stretched(a[0]->o, P(self, "OrgX").f + P(self, "CurX").f, P(self, "OrgY").f + P(self, "CurY").f,
                               a[1]->f, a[2]->f, cs.draw_color(), static_cast<std::uint8_t>(P(self, "Style").i));
        advance(self, a[1]->f, a[2]->f);
    });
    reg("DrawTileScaled", [&rt, P, advance](Frame&, Object* self, Args& a, Value&) {
        if (!rt.canvas || !a[0]->o) return;
        CanvasSystem& cs = *rt.canvas;
        auto [tw, th] = cs.texture_size(a[0]->o);
        const float w = tw * a[1]->f, h = th * a[2]->f;
        cs.draw_tile(a[0]->o, P(self, "OrgX").f + P(self, "CurX").f, P(self, "OrgY").f + P(self, "CurY").f, w, h, 0, 0, tw,
                     th, cs.draw_color(), static_cast<std::uint8_t>(P(self, "Style").i));
        advance(self, w, h);
    });
    reg("DrawTileJustified", [&rt, P](Frame&, Object* self, Args& a, Value&) {
        if (!rt.canvas) return;
        CanvasSystem& cs = *rt.canvas;
        auto [tw, th] = cs.texture_size(a[0]->o);
        const float bw = a[2]->f, bh = a[3]->f;
        if (tw <= 0 || th <= 0) return;
        const float scale = std::min(bw / tw, bh / th);
        const float w = tw * scale, h = th * scale;
        float x = P(self, "OrgX").f + P(self, "CurX").f, y = P(self, "OrgY").f + P(self, "CurY").f;
        if (a[1]->i == 1) x += (bw - w) / 2, y += (bh - h) / 2;
        if (a[1]->i == 2) x += bw - w, y += bh - h;
        cs.draw_tile(a[0]->o, x, y, w, h, 0, 0, tw, th, cs.draw_color(), static_cast<std::uint8_t>(P(self, "Style").i));
    });
    C(WrapStringToArray) {
        USE;
        if (!rt.canvas) return;
        auto lines = rt.canvas->wrap(P(self, "Font").o, a[0]->s, a[2]->f);
        a[1]->type = ValueType::Array;
        a[1]->elems.clear();
        for (auto& l : lines) a[1]->elems.push_back(Value::string(l));
    });
    // 3D views inside the 2D canvas come with the renderer hookup.
    C(DrawActor) { USE; });
    C(DrawActorOnHud) { USE; });
    C(DrawPortal) { USE; });
    C(CreateNativeFont) { USE; r = Value::object(nullptr); });
#undef C
#undef USE
}

}  // namespace lapifors::vm
