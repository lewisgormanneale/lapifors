#include "vm/gui.h"

#include <algorithm>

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

void GuiSystem::draw_component(Object* c) {
    if (!c || !P(c, "bVisible").as_bool()) return;
    Object* canvas = canvas_.canvas();
    update_bounds(c);
    if (has_delegate(c, "OnPreDraw")) call_bool_delegate(c, "OnPreDraw", {Value::object(canvas)});
    update_bounds(c);  // OnPreDraw may move it
    const float l = actual_left(c), t = actual_top(c), w = actual_width(c), h = actual_height(c);
    const int state = P(c, "MenuState").i;
    const bool skip_native = has_delegate(c, "OnDraw") && call_bool_delegate(c, "OnDraw", {Value::object(canvas)});
    if (!skip_native) {
        Object* style = P(c, "Style").o;
        if (page_class_ && c->is_a(page_class_)) {
            if (Object* bg = P(c, "Background").o)
                canvas_.draw_tile(bg, l, t, w, h, 0, 0, canvas_.texture_size(bg)[0], canvas_.texture_size(bg)[1],
                                  canvas_.color_of(P(c, "BackgroundColor")),
                                  static_cast<std::uint8_t>(P(c, "BackgroundRStyle").i));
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
                if (Object* g = P(c, "Graphic").o) {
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
    if (multi_class_ && c->is_a(multi_class_))
        for (Object* child : sorted_controls(c)) draw_component(child);
    if (has_delegate(c, "OnRender")) call_delegate(c, "OnRender", {Value::object(canvas)});
}

void GuiSystem::draw(Object* canvas) {
    if (!controller || !P(controller, "bVisible").as_bool()) return;
    (void)canvas;
    std::vector<Object*> pages;
    for (const Value& v : P(controller, "MenuStack").elems)
        if (v.o) pages.push_back(v.o);
    for (Object* page : pages) draw_component(page);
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

Object* GuiSystem::control_at(Object* c, float x, float y) {
    if (!c || !P(c, "bVisible").as_bool()) return nullptr;
    if (multi_class_ && c->is_a(multi_class_)) {
        auto children = sorted_controls(c);
        for (auto it = children.rbegin(); it != children.rend(); ++it)
            if (Object* hit = control_at(*it, x, y)) return hit;
    }
    if (page_class_ && c->is_a(page_class_)) return nullptr;
    if (!P(c, "bAcceptsInput").as_bool() || P(c, "MenuState").i == kDisabled) return nullptr;
    // Decorations (a button used only as a frame: nothing but its own default
    // handlers is listening) let the pointer through to the control under them.
    bool handles = false;
    for (const char* d : {"OnClick", "OnDblClick", "OnRightClick", "OnMousePressed", "OnMouseRelease", "OnWatch",
                          "OnKeyEvent", "OnChange", "OnActivate"}) {
        const Value& v = P(c, (std::string("__") + d + "__Delegate").c_str());
        if (v.type == ValueType::Delegate && v.i && v.o && v.o != c) handles = true;
    }
    if (!handles && !(multi_class_ && c->is_a(multi_class_))) return nullptr;
    const float l = actual_left(c), t = actual_top(c);
    if (x >= l && y >= t && x <= l + actual_width(c) && y <= t + actual_height(c)) return c;
    return nullptr;
}

void GuiSystem::mouse_move(float x, float y) {
    if (!controller) return;
    P(controller, "LastMouseX") = P(controller, "MouseX");
    P(controller, "LastMouseY") = P(controller, "MouseY");
    P(controller, "MouseX") = Value::flt(std::clamp(x, 0.0f, res_x));
    P(controller, "MouseY") = Value::flt(std::clamp(y, 0.0f, res_y));
    if (!active()) return;
    Object* hit = control_at(active_page(), x, y);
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

bool GuiSystem::key_event(int key, int action, float delta) {
    if (!active()) return false;
    Object* page = active_page();
    // The left button goes to the control under the pointer, as the engine did.
    Object* focused = P(controller, "FocusedControl").o;
    if (key == kKeyLeftMouse) {
        Object* hit = control_at(page, P(controller, "MouseX").f, P(controller, "MouseY").f);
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
    if (action != kActionPress) return action == kActionRelease;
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
        default: return false;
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
    reg("GUIController", "GetMapList", [](Frame&, Object*, Args&, Value&) {});
    reg("GUIController", "MouseEmulation", [](Frame&, Object*, Args&, Value&) {});
    reg("GUIController", "ResetKeyboard", [](Frame&, Object*, Args&, Value&) {});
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
