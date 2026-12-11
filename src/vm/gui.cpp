#include "vm/gui.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "platform/screen_sizes.h"
#include "platform/text.h"

namespace lapifors::vm {

namespace {

constexpr int kBlurry = 0, kWatched = 1, kFocused = 2, kPressed = 3, kDisabled = 4;

// Win* values up to 1 are fractions of the parent (or screen); larger ones are pixels.
float scaled(float v, float of) { return v <= 1.0f ? v * of : v; }

}  // namespace

GuiSystem::GuiSystem(Runtime& rt, CanvasSystem& canvas) : rt_(rt), canvas_(canvas) {
    rt.gui = this;
    page_class_ = rt.find_class("GUI", "GUIPage");
    multi_class_ = rt.find_class("GUI", "GUIMultiComponent");
    image_class_ = rt.find_class("GUI", "GUIImage");
    label_class_ = rt.find_class("GUI", "GUILabel");
    button_class_ = rt.find_class("GUI", "GUIButton");
    gfx_button_class_ = rt.find_class("GUI", "GUIGFXButton");
    component_class_ = rt.find_class("GUI", "GUIComponent");
    combo_class_ = rt.find_class("GUI", "GUIComboBox");
    menu_option_class_ = rt.find_class("GUI", "GUIMenuOption");
    list_box_base_class_ = rt.find_class("GUI", "GUIListBoxBase");
    vert_scroll_bar_class_ = rt.find_class("GUI", "GUIVertScrollBar");
    slider_class_ = rt.find_class("GUI", "GUISlider");
    edit_box_class_ = rt.find_class("GUI", "GUIEditBox");
    list_base_class_ = rt.find_class("GUI", "GUIListBase");
    list_class_ = rt.find_class("GUI", "GUIList");
}

bool GuiSystem::active() const {
    return controller && rt_.prop(controller, "bActive").as_bool() && rt_.prop(controller, "ActivePage").o;
}

Object* GuiSystem::active_page() { return controller ? P(controller, "ActivePage").o : nullptr; }

// ---- Layout ----

float GuiSystem::actual_left(Object* c) {
    const float v = P(c, "WinLeft").f;
    Object* owner = P(c, "MenuOwner").o;
    if (P(c, "bBoundToParent").as_bool() && owner) return actual_left(owner) + scaled(v, actual_width(owner));
    return scaled(v, res_x);
}

float GuiSystem::actual_top(Object* c) {
    const float v = P(c, "WinTop").f;
    Object* owner = P(c, "MenuOwner").o;
    if (P(c, "bBoundToParent").as_bool() && owner) return actual_top(owner) + scaled(v, actual_height(owner));
    return scaled(v, res_y);
}

float GuiSystem::actual_width(Object* c) {
    const float v = P(c, "WinWidth").f;
    Object* owner = P(c, "MenuOwner").o;
    if (P(c, "bScaleToParent").as_bool() && owner) return scaled(v, actual_width(owner));
    return scaled(v, res_x);
}

float GuiSystem::actual_height(Object* c) {
    const float v = P(c, "WinHeight").f;
    Object* owner = P(c, "MenuOwner").o;
    if (P(c, "bScaleToParent").as_bool() && owner) return scaled(v, actual_height(owner));
    return scaled(v, res_y);
}

void GuiSystem::update_bounds(Object* c) {
    const float l = actual_left(c), t = actual_top(c), w = actual_width(c), h = actual_height(c);
    // Bounds and ClientBounds are float[4] fixed arrays: consecutive slots.
    Property* bounds = c->cls->find_property(intern("Bounds"));
    Property* client = c->cls->find_property(intern("ClientBounds"));
    const float values[4] = {l, t, l + w, t + h};
    for (Property* p : {bounds, client}) {
        if (!p) continue;
        for (int i = 0; i < 4 && i < p->array_dim; ++i) c->props[static_cast<std::size_t>(p->slot + i)] = Value::flt(values[i]);
    }
}

void GuiSystem::initialize_controls(Object* multi) {
    // The page's controls are its GUIComponent-valued variables, in declaration
    // order: those its own classes declare, below GUIMultiComponent (whose and
    // whose parents' variables, such as Outer and MenuOwner, are links).
    Value& controls = P(multi, "Controls");
    controls.type = ValueType::Array;
    const int first_own_slot = multi_class_ ? multi_class_->num_slots : 0;
    for (Property* p : multi->cls->properties) {
        if (p->slot < first_own_slot) continue;
        if (p->kind != PropKind::Object || p->name == intern("MenuOwner") || p->name == intern("FocusedControl") ||
            p->name == intern("FocusInstead") || p->name == intern("FriendlyLabel") || p->name == intern("Controller"))
            continue;
        for (int i = 0; i < p->array_dim; ++i) {
            Object* o = multi->props[static_cast<std::size_t>(p->slot + i)].o;
            if (!o || o == multi || !o->is_a(component_class_)) continue;
            // Links between controls (ParentPage, LinkOverrides...) are not children.
            if (p->name == intern("ParentPage") || p->name == intern("Links") || p->name == intern("LinkOverrides") ||
                p->name == intern("SkipControl"))
                continue;
            const bool present = std::any_of(controls.elems.begin(), controls.elems.end(),
                                             [&](const Value& v) { return v.o == o; });
            if (!present) controls.elems.push_back(Value::object(o));
        }
    }
}

std::vector<Object*> GuiSystem::sorted_controls(Object* multi) {
    std::vector<Object*> out;
    for (const Value& v : P(multi, "Controls").elems)
        if (v.o) out.push_back(v.o);
    std::stable_sort(out.begin(), out.end(),
                     [&](Object* a, Object* b) { return P(a, "RenderWeight").f < P(b, "RenderWeight").f; });
    return out;
}

// ---- Delegates ----

bool GuiSystem::has_delegate(Object* c, const char* name) {
    const Value& d = P(c, (std::string("__") + name + "__Delegate").c_str());
    return d.type == ValueType::Delegate && d.i != 0;
}

void GuiSystem::call_delegate(Object* c, const char* name, std::vector<Value> args) {
    const Value d = P(c, (std::string("__") + name + "__Delegate").c_str());
    if (d.type != ValueType::Delegate || d.i == 0) return;
    Object* target = d.o ? d.o : c;
    if (Function* fn = rt_.find_function(target, d.i)) rt_.call(target, fn, std::move(args));
}

bool GuiSystem::call_bool_delegate(Object* c, const char* name, std::vector<Value> args) {
    const Value d = P(c, (std::string("__") + name + "__Delegate").c_str());
    if (d.type != ValueType::Delegate || d.i == 0) return false;
    Object* target = d.o ? d.o : c;
    Function* fn = rt_.find_function(target, d.i);
    return fn && rt_.call(target, fn, std::move(args)).as_bool();
}

// ---- Fonts and styles ----

Object* GuiSystem::menu_font(const std::string& name) {
    if (!controller) return nullptr;
    for (const Value& f : P(controller, "FontStack").elems)
        if (f.o && iequals(P(f.o, "KeyName").s, name)) return f.o;
    return nullptr;
}

Object* GuiSystem::font_for(Object* gui_font) {
    if (!gui_font) return nullptr;
    const auto& names = P(gui_font, "FontArrayNames").elems;
    if (names.empty()) return nullptr;
    std::size_t i = 0;
    if (!P(gui_font, "bFixedSize").as_bool()) {
        const auto& res = P(gui_font, "FontArrayResolutions").elems;
        while (i < res.size() && res_x > static_cast<float>(res[i].i)) ++i;
    }
    i = std::min(i, names.size() - 1);
    return rt_.call(gui_font, "LoadFont", {Value::integer(static_cast<std::int32_t>(i))}).o;
}

Object* GuiSystem::style(const std::string& name) {
    if (!controller || name.empty()) return nullptr;
    for (const Value& s : P(controller, "StyleStack").elems)
        if (s.o && iequals(P(s.o, "KeyName").s, name)) return s.o;
    return nullptr;
}

void GuiSystem::draw_image(Object* image, Object* tex, int image_style, int align, Rgba color, int render_style,
                           float l, float t, float w, float h, int x1, int y1, int x2, int y2) {
    (void)image;
    if (!tex) return;
    auto [tw, th] = canvas_.texture_size(tex);
    if (tw <= 0 || th <= 0) return;
    // A part of the texture, when x1..y2 say so.
    float u = 0, v = 0, ul = tw, vl = th;
    if (x1 >= 0 && y1 >= 0 && x2 > x1 && y2 > y1) {
        u = static_cast<float>(x1);
        v = static_cast<float>(y1);
        ul = static_cast<float>(x2 - x1);
        vl = static_cast<float>(y2 - y1);
    }
    const auto style = static_cast<std::uint8_t>(render_style);
    switch (image_style) {
        case 0:  // Normal: actual size at the top left
            canvas_.draw_tile_clipped(tex, l, t, ul, vl, u, v, ul, vl, color, style, l, t, l + w, t + h);
            break;
        case 1:  // Stretched (corners kept)
            canvas_.draw_tile_stretched(tex, l, t, w, h, color, style);
            break;
        case 2:  // Scaled to fill
            canvas_.draw_tile(tex, l, t, w, h, u, v, ul, vl, color, style);
            break;
        case 3:  // Bound: actual size, clipped to the box
            canvas_.draw_tile_clipped(tex, l, t, ul, vl, u, v, ul, vl, color, style, l, t, l + w, t + h);
            break;
        case 4: {  // Justified: keep the aspect ratio
            const float s = std::min(w / ul, h / vl);
            const float dw = ul * s, dh = vl * s;
            float x = l, y = t;
            if (align == 1) x += (w - dw) / 2, y += (h - dh) / 2;
            if (align == 2) x += w - dw, y += h - dh;
            canvas_.draw_tile(tex, x, y, dw, dh, u, v, ul, vl, color, style);
            break;
        }
        default: break;
    }
}

void GuiSystem::style_draw(Object* style, int state, float l, float t, float w, float h) {
    if (!style || state < 0 || state > 4) return;
    if (call_bool_delegate(style, "OnDraw", {Value::object(canvas_.canvas()), Value::byte(static_cast<std::uint8_t>(state)),
                                             Value::flt(l), Value::flt(t), Value::flt(w), Value::flt(h)}))
        return;
    auto slot = [&](const char* name) -> const Value& {
        Property* p = style->cls->find_property(intern(name));
        static const Value none;
        return p ? style->props[static_cast<std::size_t>(p->slot + state)] : none;
    };
    Object* img = slot("Images").o;
    if (!img) return;
    draw_image(nullptr, img, slot("ImgStyle").i, 0, canvas_.color_of(slot("ImgColors")), slot("RStyles").i, l, t, w, h,
               -1, -1, -1, -1);
}

void GuiSystem::style_draw_text(Object* style, int state, float l, float t, float w, float h, int align,
                                const std::string& text) {
    if (!style || state < 0 || state > 4 || text.empty()) return;
    if (call_bool_delegate(style, "OnDrawText",
                           {Value::object(canvas_.canvas()), Value::byte(static_cast<std::uint8_t>(state)), Value::flt(l),
                            Value::flt(t), Value::flt(w), Value::flt(h), Value::byte(static_cast<std::uint8_t>(align)),
                            Value::string(text)}))
        return;
    Property* fonts = style->cls->find_property(intern("Fonts"));
    Property* colors = style->cls->find_property(intern("FontColors"));
    Property* borders = style->cls->find_property(intern("BorderOffsets"));
    if (!fonts || !colors) return;
    Object* font = font_for(style->props[static_cast<std::size_t>(fonts->slot + state)].o);
    const Rgba color = canvas_.color_of(style->props[static_cast<std::size_t>(colors->slot + state)]);
    float bl = 0, bt = 0, br = 0, bb = 0;
    if (borders && borders->array_dim >= 4) {
        bl = static_cast<float>(style->props[static_cast<std::size_t>(borders->slot)].i);
        bt = static_cast<float>(style->props[static_cast<std::size_t>(borders->slot + 1)].i);
        br = static_cast<float>(style->props[static_cast<std::size_t>(borders->slot + 2)].i);
        bb = static_cast<float>(style->props[static_cast<std::size_t>(borders->slot + 3)].i);
    }
    // Borders only when the box has room for them.
    if (bl + br >= w) bl = br = 0;
    if (bt + bb >= h) bt = bb = 0;
    const float x0 = l + bl, x1 = l + w - br, y0 = t + bt, y1 = t + h - bb;
    auto [tw, th] = canvas_.measure(font, text);
    float x = x0;
    if (align == 1) x = (x0 + x1 - tw) / 2;
    if (align == 2) x = x1 - tw;
    const float y = (y0 + y1 - th) / 2;
    canvas_.draw_text(font, text, x, y, color, kStyleAlpha);
}

// ---- Drawing ----

void GuiSystem::draw_label_text(Object* c, Object* style, int state, float l, float t, float w, float h) {
    const std::string& text = P(c, "Caption").s;
    if (text.empty()) return;
    Property* fonts = style->cls->find_property(intern("Fonts"));
    Property* colors = style->cls->find_property(intern("FontColors"));
    if (!fonts || !colors) return;
    Object* font = font_for(style->props[static_cast<std::size_t>(fonts->slot + state)].o);
    const Rgba color = canvas_.color_of(style->props[static_cast<std::size_t>(colors->slot + state)]);
    const int align = P(c, "TextAlign").i;
    const bool multi = P(c, "bMultiLine").as_bool();
    const std::vector<std::string> lines = multi ? canvas_.wrap(font, text, w) : std::vector<std::string>{text};
    const float lh = canvas_.measure(font, "A")[1];
    const float block = lh * static_cast<float>(lines.size());
    // One line is centred in the box; wrapped text starts at the top unless
    // the label asks for it centred too (bVerticalAllignment).
    float y = (!multi || P(c, "bVerticalAllignment").as_bool()) ? t + (h - block) / 2 : t;
    for (const auto& line : lines) {
        const float lw = canvas_.measure(font, line)[0];
        float x = l;
        if (align == 1) x = l + (w - lw) / 2;
        if (align == 2) x = l + w - lw;
        canvas_.draw_text(font, line, x, y, color, kStyleAlpha, l, l + w);
        y += lh;
    }
}

void GuiSystem::draw_component(Object* c) {
    if (!c || !P(c, "bVisible").as_bool()) return;
    Object* canvas = canvas_.canvas();
    update_bounds(c);
    if (has_delegate(c, "OnPreDraw")) call_bool_delegate(c, "OnPreDraw", {Value::object(canvas)});
    update_bounds(c);  // OnPreDraw may move it
    layout_native(c);
    const float l = actual_left(c), t = actual_top(c), w = actual_width(c), h = actual_height(c);
    const int state = P(c, "MenuState").i;
    // A page's background goes under whatever its OnDraw draws.
    if (page_class_ && c->is_a(page_class_))
        if (Object* bg = P(c, "Background").o)
            canvas_.draw_tile(bg, l, t, w, h, 0, 0, canvas_.texture_size(bg)[0], canvas_.texture_size(bg)[1],
                              canvas_.color_of(P(c, "BackgroundColor")), static_cast<std::uint8_t>(P(c, "BackgroundRStyle").i));
    // KW's UGUIPage::Draw (GUI.dll) draws the background, then the controls,
    // then calls OnDraw with its answer ignored: a page's OnDraw draws over its
    // controls (the vendor's price sits on its scroll image). Other components
    // ask OnDraw first and skip their own drawing when it answers true.
    const bool page = page_class_ && c->is_a(page_class_);
    const bool skip_native = !page && has_delegate(c, "OnDraw") && call_bool_delegate(c, "OnDraw", {Value::object(canvas)});
    if (!skip_native) {
        Object* style = P(c, "Style").o;
        if (page_class_ && c->is_a(page_class_)) {
        } else if (slider_class_ && c->is_a(slider_class_)) {
            draw_slider(c, state, l, t, w, h);
        } else if (edit_box_class_ && c->is_a(edit_box_class_)) {
            draw_edit_box(c, state, l, t, w, h);
        } else if (list_base_class_ && c->is_a(list_base_class_)) {
            draw_list(c, state, l, t, w, h);
        } else if (label_class_ && c->is_a(label_class_) && style) {
            // KW's labels with a style draw its box and use its fonts and colours.
            style_draw(style, state, l, t, w, h);
            draw_label_text(c, style, state, l, t, w, h);
        } else if (image_class_ && c->is_a(image_class_)) {
            draw_image(c, P(c, "Image").o, P(c, "ImageStyle").i, P(c, "ImageAlign").i, canvas_.color_of(P(c, "ImageColor")),
                       P(c, "ImageRenderStyle").i, l, t, w, h, P(c, "X1").i, P(c, "Y1").i, P(c, "X2").i, P(c, "Y2").i);
        } else if (label_class_ && c->is_a(label_class_)) {
            if (!P(c, "bTransparent").as_bool()) {
                Object* white = nullptr;
                if (controller) {
                    Property* pens = controller->cls->find_property(intern("DefaultPens"));
                    if (pens) white = controller->props[static_cast<std::size_t>(pens->slot)].o;
                }
                if (white)
                    canvas_.draw_tile(white, l, t, w, h, 0, 0, canvas_.texture_size(white)[0],
                                      canvas_.texture_size(white)[1], canvas_.color_of(P(c, "BackColor")), kStyleAlpha);
            }
            const std::string& text = P(c, "Caption").s;
            if (!text.empty()) {
                Object* font = font_for(menu_font(P(c, "TextFont").s));
                const Rgba color = canvas_.color_of(state == kFocused ? P(c, "FocusedTextColor") : P(c, "TextColor"));
                const int align = P(c, "TextAlign").i;
                std::vector<std::string> lines = P(c, "bMultiLine").as_bool() ? canvas_.wrap(font, text, w)
                                                                               : std::vector<std::string>{text};
                float lh = canvas_.measure(font, "A")[1];
                float y = P(c, "bMultiLine").as_bool() ? t : t + (h - lh) / 2;
                for (const auto& line : lines) {
                    const float lw = canvas_.measure(font, line)[0];
                    float x = l;
                    if (align == 1) x = l + (w - lw) / 2;
                    if (align == 2) x = l + w - lw;
                    canvas_.draw_text(font, line, x, y, color, static_cast<std::uint8_t>(P(c, "TextStyle").i), l, l + w);
                    y += lh;
                }
            }
        } else if (button_class_ && c->is_a(button_class_)) {
            style_draw(style, state, l, t, w, h);
            if (gfx_button_class_ && c->is_a(gfx_button_class_)) {
                // A check box shows its mark only while checked.
                Object* g = P(c, "Graphic").o;
                if (P(c, "bCheckBox").as_bool() && !P(c, "bChecked").as_bool()) g = nullptr;
                if (g) {
                    const int pos = P(c, "Position").i;  // ICP_Normal, Center, Scaled, Stretched, Bound
                    auto [gw, gh] = canvas_.texture_size(g);
                    const Rgba white{255, 255, 255, 255};
                    if (pos == 1)
                        canvas_.draw_tile(g, l + (w - gw) / 2, t + (h - gh) / 2, gw, gh, 0, 0, gw, gh, white, kStyleAlpha);
                    else if (pos == 2 || pos == 3)
                        canvas_.draw_tile(g, l, t, w, h, 0, 0, gw, gh, white, kStyleAlpha);
                    else
                        canvas_.draw_tile_clipped(g, l, t, gw, gh, 0, 0, gw, gh, white, kStyleAlpha, l, t, l + w, t + h);
                }
            }
            style_draw_text(style, state, l, t, w, h, 1, P(c, "Caption").s);
        } else if (style && !(multi_class_ && c->is_a(multi_class_))) {
            style_draw(style, state, l, t, w, h);
        }
    }
    if (multi_class_ && c->is_a(multi_class_)) {
        Object* popup = combo_class_ && c->is_a(combo_class_) ? P(c, "MyListBox").o : nullptr;
        for (Object* child : sorted_controls(c)) {
            if (child == popup && P(child, "bVisible").as_bool()) {
                popups_.push_back(child);  // drawn over the page, after it
                continue;
            }
            draw_component(child);
        }
    }
    if (page && has_delegate(c, "OnDraw")) call_bool_delegate(c, "OnDraw", {Value::object(canvas)});
    if (has_delegate(c, "OnRender")) call_delegate(c, "OnRender", {Value::object(canvas)});
}

void GuiSystem::draw(Object* canvas) {
    if (!controller || !P(controller, "bVisible").as_bool()) return;
    (void)canvas;
    std::vector<Object*> pages;
    for (const Value& v : P(controller, "MenuStack").elems)
        if (v.o) pages.push_back(v.o);
    popups_.clear();
    for (Object* page : pages) draw_component(page);
    for (std::size_t i = 0; i < popups_.size(); ++i) draw_component(popups_[i]);
    popups_drawn_ = popups_;
    // Mouse cursor
    if (!P(controller, "bHideMouseCursor").as_bool() && !pages.empty()) {
        const auto& cursors = P(controller, "MouseCursors").elems;
        if (!cursors.empty() && cursors[0].o) {
            Object* cur = cursors[0].o;
            auto [cw, ch] = canvas_.texture_size(cur);
            float ox = 0, oy = 0;
            const auto& offsets = P(controller, "MouseCursorOffset").elems;
            if (!offsets.empty() && offsets[0].elems.size() >= 2) {
                ox = offsets[0].elems[0].as_float();
                oy = offsets[0].elems[1].as_float();
            }
            canvas_.draw_tile(cur, P(controller, "MouseX").f - ox * cw, P(controller, "MouseY").f - oy * ch, cw, ch, 0, 0, cw,
                              ch, Rgba{}, kStyleAlpha);
        }
    }
}

// ---- Input ----

bool GuiSystem::control_handles_input(Object* c) {
    // Decorations (a button used only as a frame: nothing but its own default
    // handlers is listening) let the pointer through to the control under them.
    for (const char* d : {"OnClick", "OnDblClick", "OnRightClick", "OnMousePressed", "OnMouseRelease", "OnWatch",
                          "OnKeyEvent", "OnChange", "OnActivate"}) {
        const Value& v = P(c, (std::string("__") + d + "__Delegate").c_str());
        if (v.type == ValueType::Delegate && v.i && v.o && v.o != c) return true;
    }
    return false;
}

Object* GuiSystem::control_at(Object* c, float x, float y) {
    if (!c || !P(c, "bVisible").as_bool()) return nullptr;
    if (multi_class_ && c->is_a(multi_class_)) {
        auto children = sorted_controls(c);
        for (auto it = children.rbegin(); it != children.rend(); ++it)
            if (Object* hit = control_at(*it, x, y)) return hit;
    }
    if (page_class_ && c->is_a(page_class_)) return nullptr;
    if (!P(c, "bAcceptsInput").as_bool() || P(c, "MenuState").i == kDisabled) return nullptr;
    if (!control_handles_input(c) && !(multi_class_ && c->is_a(multi_class_))) return nullptr;
    const float l = actual_left(c), t = actual_top(c);
    if (x >= l && y >= t && x <= l + actual_width(c) && y <= t + actual_height(c)) return c;
    return nullptr;
}

Object* GuiSystem::control_under(float x, float y) {
    if (!active()) return nullptr;
    for (auto it = popups_drawn_.rbegin(); it != popups_drawn_.rend(); ++it)
        if (P(*it, "bVisible").as_bool())
            if (Object* hit = control_at(*it, x, y)) return hit;
    return control_at(active_page(), x, y);
}

void GuiSystem::mouse_move(float x, float y) {
    if (!controller) return;
    P(controller, "LastMouseX") = P(controller, "MouseX");
    P(controller, "LastMouseY") = P(controller, "MouseY");
    P(controller, "MouseX") = Value::flt(std::clamp(x, 0.0f, res_x));
    P(controller, "MouseY") = Value::flt(std::clamp(y, 0.0f, res_y));
    if (!active()) return;
    // A control the left button is held on follows the mouse (slider knobs,
    // scroll bar grips).
    if (pressed_ && has_delegate(pressed_, "OnCapturedMouseMove"))
        call_bool_delegate(pressed_, "OnCapturedMouseMove",
                           {Value::flt(x - P(controller, "LastMouseX").f), Value::flt(y - P(controller, "LastMouseY").f)});
    Object* hit = control_under(x, y);
    Value& active = P(controller, "ActiveControl");
    if (hit == active.o) return;
    if (Object* old = active.o) {
        const int s = P(old, "MenuState").i;
        if (s == kWatched || s == kPressed)
            rt_.call(old, "MenuStateChange", {Value::byte(P(old, "bHasFocus").as_bool() ? kFocused : kBlurry)});
    }
    active = Value::object(hit);
    if (hit && P(hit, "MenuState").i != kFocused) rt_.call(hit, "MenuStateChange", {Value::byte(kWatched)});
}

bool GuiSystem::key_event(int key, int action, float delta, bool opening) {
    if (!active()) return false;
    Object* page = active_page();
    // The left button goes to the control under the pointer, as the engine did.
    Object* focused = P(controller, "FocusedControl").o;
    if (key == kKeyLeftMouse) {
        Object* hit = control_under(P(controller, "MouseX").f, P(controller, "MouseY").f);
        if (action == kActionPress) {
            pressed_ = hit;
            if (hit) {
                rt_.call(hit, "MenuStateChange", {Value::byte(kPressed)});
                call_delegate(hit, "OnMousePressed", {Value::object(hit), Value::boolean(false)});
            }
            return true;
        }
        if (action == kActionRelease) {
            Object* was = pressed_;
            pressed_ = nullptr;
            if (was) {
                call_delegate(was, "OnMouseRelease", {Value::object(was)});
                if (P(was, "MenuState").i == kPressed)
                    rt_.call(was, "MenuStateChange", {Value::byte(hit == was ? kWatched : kBlurry)});
                if (hit == was) {
                    if (!P(was, "bNeverFocus").as_bool()) rt_.call(was, "SetFocus", {Value::object(nullptr)});
                    call_bool_delegate(was, "OnClick", {Value::object(was)});
                }
            }
            return true;
        }
        return true;
    }
    // Other keys: the page's own handling, then the focused control's.
    Value k = Value::byte(static_cast<std::uint8_t>(key)), a = Value::byte(static_cast<std::uint8_t>(action));
    if (has_delegate(page, "OnKeyEvent") && call_bool_delegate(page, "OnKeyEvent", {k, a, Value::flt(delta)})) return true;
    if (focused && focused != page && has_delegate(focused, "OnKeyEvent") &&
        call_bool_delegate(focused, "OnKeyEvent", {k, a, Value::flt(delta)}))
        return true;
    if (opening) return true;
    // While a menu is open the game gets no key presses but the console
    // key's; releases still reach it, so nothing held stays held.
    constexpr int kKeyTilde = 0xC0;
    if (action != kActionPress) return action != kActionRelease && key != kKeyTilde;
    switch (key) {
        case kKeyEnter:
        case kKeySpace:
            if (focused && focused != page) call_bool_delegate(focused, "OnClick", {Value::object(focused)});
            return true;
        case kKeyTab:
        case kKeyDown:
        case kKeyRight:
            if (focused && focused != page) rt_.call(focused, "NextControl", {Value::object(nullptr)});
            else rt_.call(page, "FocusFirst", {Value::object(nullptr)});
            return true;
        case kKeyUp:
        case kKeyLeft:
            if (focused && focused != page) rt_.call(focused, "PrevControl", {Value::object(nullptr)});
            else rt_.call(page, "FocusLast", {Value::object(nullptr)});
            return true;
        case kKeyEscape:
            // A page that does not take Escape itself is cancelled by it.
            rt_.call(controller, "CloseMenu", {Value::boolean(true)});
            return true;
        default: return key != kKeyTilde;
    }
}

bool GuiSystem::key_type(int key, const std::string& unicode) {
    if (!active()) return false;
    Object* focused = P(controller, "FocusedControl").o;
    if (focused && has_delegate(focused, "OnKeyType"))
        return call_bool_delegate(focused, "OnKeyType", {Value::byte(static_cast<std::uint8_t>(key)), Value::string(unicode)});
    return false;
}

// ---- Timers ----

void GuiSystem::set_timer(Object* c, float interval, bool repeat) {
    P(c, "TimerInterval") = Value::flt(interval);
    P(c, "TimerCountdown") = Value::flt(interval);
    P(c, "bTimerRepeat") = Value::boolean(repeat);
    if (std::find(timers_.begin(), timers_.end(), c) == timers_.end()) timers_.push_back(c);
}

void GuiSystem::kill_timer(Object* c) {
    P(c, "TimerInterval") = Value::flt(0);
    timers_.erase(std::remove(timers_.begin(), timers_.end(), c), timers_.end());
}

void GuiSystem::tick(float dt) {
    std::vector<Object*> now = timers_;
    for (Object* c : now) {
        if (P(c, "TimerInterval").f <= 0) {
            kill_timer(c);
            continue;
        }
        Value& left = P(c, "TimerCountdown");
        left.f -= dt;
        if (left.f > 0) continue;
        if (P(c, "bTimerRepeat").as_bool()) left.f += P(c, "TimerInterval").f;
        else kill_timer(c);
        rt_.call(c, "Timer", {});
    }
}

// ---- Controls the engine laid out and drew ----

void GuiSystem::set_box(Object* c, float l, float t, float w, float h) {
    if (!c) return;
    // Pixels; values up to 1 would read as fractions of the screen.
    const auto px = [](float v) { return v > 0 && v <= 1.0f ? 1.001f : v; };
    P(c, "bBoundToParent") = Value::boolean(false);
    P(c, "bScaleToParent") = Value::boolean(false);
    P(c, "WinLeft") = Value::flt(px(l));
    P(c, "WinTop") = Value::flt(px(t));
    P(c, "WinWidth") = Value::flt(px(w));
    P(c, "WinHeight") = Value::flt(std::max(0.0f, px(h)));
    update_bounds(c);
}

Object* GuiSystem::style_font(Object* style, int state) {
    if (!style || state < 0 || state > 4) return nullptr;
    Property* fonts = style->cls->find_property(intern("Fonts"));
    return fonts ? font_for(style->props[static_cast<std::size_t>(fonts->slot + state)].o) : nullptr;
}

Rgba GuiSystem::style_font_color(Object* style, int state) {
    Property* colors = style ? style->cls->find_property(intern("FontColors")) : nullptr;
    if (!colors || state < 0 || state > 4) return Rgba{255, 255, 255, 255};
    return canvas_.color_of(style->props[static_cast<std::size_t>(colors->slot + state)]);
}

float GuiSystem::list_item_height(Object* list) {
    Object* font = style_font(P(list, "Style").o, 0);
    if (!font) font = font_for(menu_font("MenuFont"));
    const float h = font ? canvas_.measure(font, "Wq")[1] : 12.0f;
    return std::max(8.0f, std::floor(h + 2));
}

void GuiSystem::layout_list(Object* list) {
    if (!list) return;
    const int ih = static_cast<int>(list_item_height(list));
    P(list, "ItemHeight") = Value::integer(ih);
    if (list_class_ && list->is_a(list_class_))
        P(list, "ItemCount") = Value::integer(static_cast<std::int32_t>(P(list, "Elements").elems.size()));
    P(list, "ItemsPerPage") = Value::integer(ih > 0 ? static_cast<int>(actual_height(list)) / ih : 0);
}

void GuiSystem::layout_native(Object* c) {
    const float l = actual_left(c), t = actual_top(c), w = actual_width(c), h = actual_height(c);
    if (menu_option_class_ && c->is_a(menu_option_class_)) {
        // A caption and its control side by side (or the caption above).
        Object* label = P(c, "MyLabel").o;
        Object* comp = P(c, "MyComponent").o;
        if (P(c, "bVerticalLayout").as_bool()) {
            set_box(label, l, t, w, h / 2);
            set_box(comp, l, t + h / 2, w, h / 2);
            return;
        }
        const float cw = P(c, "CaptionWidth").f;
        float cap = cw <= 1.0f ? w * std::max(0.0f, cw) : cw;
        const float comp_w_v = P(c, "ComponentWidth").f;
        float comp_w = comp_w_v < 0 ? w - cap : (comp_w_v <= 1.0f ? w * comp_w_v : comp_w_v);
        if (P(c, "bSquare").as_bool()) comp_w = h;
        comp_w = std::clamp(comp_w, 0.0f, w);
        const bool flipped = P(c, "bFlipped").as_bool();
        const float cap_l = flipped ? l + w - cap : l;
        const float area_l = flipped ? l : l + cap, area_w = w - cap;
        float comp_l = area_l;
        const int just = P(c, "ComponentJustification").i;
        if (just == 1) comp_l = area_l + (area_w - comp_w) / 2;
        if (just == 2) comp_l = area_l + area_w - comp_w;
        set_box(label, cap_l, t, cap, h);
        set_box(comp, comp_l, t, comp_w, h);
        return;
    }
    if (combo_class_ && c->is_a(combo_class_)) {
        // Text, the drop-down button at the right, and the list below.
        set_box(P(c, "Edit").o, l, t, w - h, h);
        set_box(P(c, "MyShowListBtn").o, l + w - h, t, h, h);
        if (Object* box = P(c, "MyListBox").o) {
            Object* list = P(c, "List").o ? P(c, "List").o : P(box, "MyList").o;
            const float ih = list ? list_item_height(list) : 12.0f;
            const int count = list ? static_cast<int>(P(list, "Elements").elems.size()) : 0;
            const int rows = std::max(1, std::min(count, std::max(1, P(c, "MaxVisibleItems").i)));
            set_box(box, l, t + h, w, ih * static_cast<float>(rows) + 2);
        }
        return;
    }
    if (list_box_base_class_ && c->is_a(list_box_base_class_)) {
        // The list fills the box; a scroll bar at the right when it needs one.
        Object* list = P(c, "MyList").o;
        Object* bar = P(c, "MyScrollBar").o;
        if (!list) return;
        set_box(list, l, t, w, h);
        layout_list(list);
        const bool need_bar = P(list, "ItemCount").i > P(list, "ItemsPerPage").i;
        if (bar) {
            const float bw = std::min(w / 3, std::max(12.0f, std::min(24.0f, P(bar, "WinWidth").f > 1 ? P(bar, "WinWidth").f : 16.0f)));
            P(bar, "bVisible") = Value::boolean(need_bar && P(c, "bVisible").as_bool());
            if (need_bar) {
                set_box(list, l, t, w - bw, h);
                layout_list(list);
                set_box(bar, l + w - bw, t, bw, h);
            }
        }
        return;
    }
    if (vert_scroll_bar_class_ && c->is_a(vert_scroll_bar_class_)) {
        Object* up = P(c, "MyUpButton").o;
        Object* down = P(c, "MyDownButton").o;
        Object* zone = P(c, "MyScrollZone").o;
        Object* grip = P(c, "MyGripButton").o;
        const float b = std::min(w, h / 3);
        set_box(up, l, t, w, b);
        set_box(down, l, t + h - b, w, b);
        const float zt = t + b, zh = std::max(0.0f, h - 2 * b);
        set_box(zone, l, zt, w, zh);
        Object* list = P(c, "MyList").o;
        float gh = zh;
        if (list && P(list, "ItemCount").i > 0)
            gh = zh * std::min(1.0f, static_cast<float>(P(list, "ItemsPerPage").i) / static_cast<float>(P(list, "ItemCount").i));
        gh = std::clamp(gh, std::min(b, zh), zh);
        P(c, "GripHeight") = Value::flt(gh);
        set_box(grip, l, zt + std::clamp(P(c, "GripTop").f, 0.0f, 1.0f) * (zh - gh), w, gh);
        return;
    }
    if (list_base_class_ && c->is_a(list_base_class_)) layout_list(c);
}

void GuiSystem::draw_slider(Object* c, int state, float l, float t, float w, float h) {
    style_draw(P(c, "Style").o, state, l, t, w, h);
    const float lo = P(c, "MinValue").f, hi = P(c, "MaxValue").f;
    const float perc = hi > lo ? std::clamp((P(c, "Value").f - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
    // The knob: the button style's picture at its own shape, as tall as the bar.
    Object* knob_style = P(c, "ButtonStyle").o ? P(c, "ButtonStyle").o : P(c, "Style").o;
    float kw = h;
    if (Property* imgs = knob_style ? knob_style->cls->find_property(intern("Images")) : nullptr)
        if (Object* img = knob_style->props[static_cast<std::size_t>(imgs->slot)].o) {
            auto [tw, th] = canvas_.texture_size(img);
            if (tw > 0 && th > 0) kw = h * tw / th;
        }
    kw = std::min(kw, w);
    const float kx = l + perc * (w - kw);
    style_draw(knob_style, state == kDisabled ? kDisabled : (state == kBlurry ? kBlurry : kWatched), kx, t, kw, h);
    if (Object* cap = P(c, "CaptionStyle").o) {
        std::string text;
        const Value d = P(c, "__OnDrawCaption__Delegate");
        if (d.type == ValueType::Delegate && d.i) {
            Object* target = d.o ? d.o : c;
            if (Function* fn = rt_.find_function(target, d.i)) text = rt_.call(target, fn, {}).s;
        }
        style_draw_text(cap, state, l, t, w, h, 1, text);
    }
}

void GuiSystem::draw_edit_box(Object* c, int state, float l, float t, float w, float h) {
    Object* style = P(c, "Style").o;
    style_draw(style, state, l, t, w, h);
    std::string text = P(c, "TextStr").s;
    if (P(c, "bMaskText").as_bool()) text.assign(text.size(), '*');
    Object* font = style_font(style, state);
    if (!font) return;
    float bl = 0, br = 0;
    if (Property* b = style->cls->find_property(intern("BorderOffsets"))) {
        bl = static_cast<float>(style->props[static_cast<std::size_t>(b->slot)].i);
        br = b->array_dim > 2 ? static_cast<float>(style->props[static_cast<std::size_t>(b->slot + 2)].i) : bl;
        if (bl + br >= w) bl = br = 0;
    }
    const float th = canvas_.measure(font, "A")[1];
    const float y = t + (h - th) / 2;
    const Rgba color = style_font_color(style, state);
    const float x = l + bl;
    canvas_.draw_text(font, text, x, y, color, kStyleAlpha, x, l + w - br);
    // The caret, while it is being typed in.
    if (state == kFocused && !P(c, "bReadOnly").as_bool()) {
        const int caret = std::clamp(P(c, "CaretPos").i, 0, static_cast<int>(text.size()));
        const float cx = x + canvas_.measure(font, std::string_view(text).substr(0, static_cast<std::size_t>(caret)))[0];
        if (std::fmod(rt_.time, 1.0) < 0.5) canvas_.draw_text(font, "|", cx, y, color, kStyleAlpha, x, l + w - br);
    }
}

void GuiSystem::draw_list(Object* c, int state, float l, float t, float w, float h) {
    Object* style = P(c, "Style").o;
    style_draw(style, state, l, t, w, h);
    const int ih = P(c, "ItemHeight").i;
    if (ih <= 0) return;
    const auto& elements = list_class_ && c->is_a(list_class_) ? P(c, "Elements").elems : std::vector<Value>{};
    const int count = P(c, "ItemCount").i, top = std::max(0, P(c, "Top").i), index = P(c, "Index").i;
    const int per_page = std::max(0, P(c, "ItemsPerPage").i);
    Object* font = style_font(style, kBlurry);
    const int align = list_class_ && c->is_a(list_class_) ? P(c, "TextAlign").i : 0;
    for (int i = top; i < count && i < top + per_page; ++i) {
        const float y = t + static_cast<float>((i - top) * ih);
        const bool selected = i == index;
        if (has_delegate(c, "OnDrawItem")) {
            call_delegate(c, "OnDrawItem",
                          {Value::object(canvas_.canvas()), Value::integer(i), Value::flt(l), Value::flt(y), Value::flt(w),
                           Value::flt(static_cast<float>(ih)), Value::boolean(selected)});
            continue;
        }
        if (selected)
            if (Object* sel = P(c, "SelectedImage").o) {
                auto [sw, sh] = canvas_.texture_size(sel);
                canvas_.draw_tile(sel, l, y, w, static_cast<float>(ih), 0, 0, sw, sh, canvas_.color_of(P(c, "SelectedBKColor")),
                                  kStyleAlpha);
            }
        if (static_cast<std::size_t>(i) >= elements.size() || elements[static_cast<std::size_t>(i)].elems.empty()) continue;
        const std::string& item = elements[static_cast<std::size_t>(i)].elems[0].s;
        if (!font || item.empty()) continue;
        const float tw = canvas_.measure(font, item)[0], th = canvas_.measure(font, "A")[1];
        float x = l + 4;
        if (align == 1) x = l + (w - tw) / 2;
        if (align == 2) x = l + w - tw - 4;
        canvas_.draw_text(font, item, x, y + (static_cast<float>(ih) - th) / 2,
                          style_font_color(style, selected ? kFocused : kBlurry), kStyleAlpha, l, l + w);
    }
}

// ---- Testing ----

std::string GuiSystem::describe(Object* page) {
    std::string out;
    const auto walk = [&](auto&& self, Object* c, int depth) -> void {
        if (!c) return;
        char line[512];
        static const char* states[] = {"blurry", "watched", "focused", "pressed", "disabled"};
        const int st = P(c, "MenuState").i;
        std::string text = P(c, "Caption").s;
        if (text.size() > 40) text = text.substr(0, 37) + "...";
        std::snprintf(line, sizeof line, "  %*s%s %s  %.0f,%.0f %.0fx%.0f %s%s%s%s%s\n", depth * 2, "", c->cls->path.c_str(),
                      name_text(c->name).c_str(), actual_left(c), actual_top(c), actual_width(c), actual_height(c),
                      st >= 0 && st <= 4 ? states[st] : "?", P(c, "bVisible").as_bool() ? "" : " hidden",
                      control_handles_input(c) ? " input" : "", text.empty() ? "" : "  \"", text.empty() ? "" : (text + "\"").c_str());
        out += line;
        std::string extra;
        if (Object* st = P(c, "Style").o) extra += " style " + P(st, "KeyName").s;
        if (image_class_ && c->is_a(image_class_) && P(c, "Image").o)
            extra += " image " + rt_.describe(P(c, "Image")) + " istyle " + std::to_string(P(c, "ImageStyle").i) + " rstyle " +
                     std::to_string(P(c, "ImageRenderStyle").i);
        if (gfx_button_class_ && c->is_a(gfx_button_class_) && P(c, "Graphic").o)
            extra += " graphic " + rt_.describe(P(c, "Graphic"));
        if (has_delegate(c, "OnDraw")) extra += " ondraw";
        if (!extra.empty()) out += std::string(static_cast<std::size_t>(depth * 2 + 4), ' ') + "-" + extra + "\n";
        if (multi_class_ && c->is_a(multi_class_))
            for (const Value& v : P(c, "Controls").elems) self(self, v.o, depth + 1);
    };
    walk(walk, page, 0);
    return out;
}

// ---- Natives ----

void register_gui_natives(Runtime& rt) {
    using Args = std::vector<Value*>;
    auto reg = [&](const char* cls, const char* name, NativeFn fn) { rt.register_native(cls, name, std::move(fn)); };
    reg("GUIComponent", "ActualLeft", [&rt](Frame&, Object* self, Args&, Value& r) { if (rt.gui) r = Value::flt(rt.gui->actual_left(self)); });
    reg("GUIComponent", "ActualTop", [&rt](Frame&, Object* self, Args&, Value& r) { if (rt.gui) r = Value::flt(rt.gui->actual_top(self)); });
    reg("GUIComponent", "ActualWidth", [&rt](Frame&, Object* self, Args&, Value& r) { if (rt.gui) r = Value::flt(rt.gui->actual_width(self)); });
    reg("GUIComponent", "ActualHeight", [&rt](Frame&, Object* self, Args&, Value& r) { if (rt.gui) r = Value::flt(rt.gui->actual_height(self)); });
    reg("GUIComponent", "SetTimer", [&rt](Frame& f, Object* self, Args& a, Value&) {
        if (rt.gui) rt.gui->set_timer(self, a[0]->f, !(f.omitted & 2) && a[1]->as_bool());
    });
    reg("GUIComponent", "KillTimer", [&rt](Frame&, Object* self, Args&, Value&) { if (rt.gui) rt.gui->kill_timer(self); });
    reg("GUIMultiComponent", "InitializeControls", [&rt](Frame&, Object* self, Args&, Value&) {
        if (rt.gui) rt.gui->initialize_controls(self);
    });
    reg("GUIController", "GetMenuFont", [&rt](Frame&, Object*, Args& a, Value& r) {
        r = Value::object(rt.gui ? rt.gui->menu_font(a[0]->s) : nullptr);
    });
    reg("GUIController", "GetStyle", [&rt](Frame&, Object*, Args& a, Value& r) {
        r = Value::object(rt.gui ? rt.gui->style(a[0]->s) : nullptr);
    });
    reg("GUIController", "GetMainMenuClass", [&rt](Frame&, Object*, Args&, Value& r) {
        // Not set in any of the game's ini files; the front end is the game's main menu.
        auto v = rt.config().get("Engine.GameEngine", "MainMenuClass");
        r = Value::string(v && !v->empty() ? *v : "HGame.HPPageFrontend");
    });
    reg("GUIController", "GetCurrentRes", [&rt](Frame&, Object*, Args&, Value& r) {
        const int w = rt.gui ? static_cast<int>(rt.gui->res_x) : 640, h = rt.gui ? static_cast<int>(rt.gui->res_y) : 480;
        r = Value::string(std::to_string(w) + "x" + std::to_string(h));
    });
    // The Video options page offers a fixed list of five sizes (512x384 to
    // 1280x960) in its script; Lapifors offers the same list as its launcher,
    // wide screens included. Otherwise as the script: keep the selection.
    rt.register_script_override("Tab_OptionsSoundVid", "CheckSupportedResolutions", [&rt](Frame&, Object* self, Args&, Value&) {
        Object* combo = self ? rt.prop(self, "cbResolution").o : nullptr;
        if (!combo) return;
        auto call = [&rt](Object* o, const char* name, std::vector<Value> args) {
            return rt.call(o, rt.find_function(o, intern(name)), std::move(args));
        };
        Object* edit = rt.prop(combo, "Edit").o;
        const std::string current = edit ? call(edit, "GetText", {}).s : std::string();
        const int count = call(combo, "ItemCount", {}).i;
        if (count > 0) call(combo, "RemoveItem", {Value::integer(0), Value::integer(count)});
        for (const ScreenSize& s : kScreenSizes) call(combo, "AddItem", {Value::string(s.text())});
        call(combo, "SetText", {Value::string(current)});
    });
    reg("GUIController", "GetMapList", [](Frame&, Object*, Args&, Value&) {});
    reg("GUIController", "MouseEmulation", [](Frame&, Object*, Args&, Value&) {});
    reg("GUIController", "ResetKeyboard", [](Frame&, Object*, Args&, Value&) {});
    reg("GUIList", "SortList", [&rt](Frame&, Object* self, Args&, Value&) {
        // By item text, ignoring case.
        auto& elems = rt.prop(self, "Elements").elems;
        std::stable_sort(elems.begin(), elems.end(), [](const Value& a, const Value& b) {
            const std::string& x = a.elems.empty() ? std::string() : a.elems[0].s;
            const std::string& y = b.elems.empty() ? std::string() : b.elems[0].s;
            return std::lexicographical_compare(x.begin(), x.end(), y.begin(), y.end(), [](char p, char q) {
                return std::tolower(static_cast<unsigned char>(p)) < std::tolower(static_cast<unsigned char>(q));
            });
        });
    });
    reg("GUIFont", "GetFont", [&rt](Frame&, Object* self, Args&, Value& r) {
        r = Value::object(rt.gui ? rt.gui->font_for(self) : nullptr);
    });
    reg("GUIStyles", "Draw", [&rt](Frame&, Object* self, Args& a, Value&) {
        if (rt.gui) rt.gui->style_draw(self, a[1]->i, a[2]->f, a[3]->f, a[4]->f, a[5]->f);
    });
    reg("GUIStyles", "DrawText", [&rt](Frame&, Object* self, Args& a, Value&) {
        if (rt.gui) rt.gui->style_draw_text(self, a[1]->i, a[2]->f, a[3]->f, a[4]->f, a[5]->f, a[6]->i, a[7]->s);
    });
}

}  // namespace lapifors::vm
