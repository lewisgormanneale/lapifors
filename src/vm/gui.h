#pragma once

// The menu system (GUI.GUIController and its pages and controls). The scripts
// build pages and react to clicks; the original engine drew the controls,
// tracked the mouse and routed keys natively, and so does this.

#include <string>
#include <vector>

#include "vm/canvas.h"
#include "vm/runtime.h"

namespace lapifors::vm {

// EInputKey and EInputAction values the menus use.
enum InputKey : int {
    kKeyLeftMouse = 0x01, kKeyRightMouse = 0x02, kKeyBackspace = 0x08, kKeyTab = 0x09, kKeyEnter = 0x0D,
    kKeyShift = 0x10, kKeyCtrl = 0x11, kKeyAlt = 0x12, kKeyEscape = 0x1B, kKeySpace = 0x20, kKeyLeft = 0x25,
    kKeyUp = 0x26, kKeyRight = 0x27, kKeyDown = 0x28,
};
enum InputAction : int { kActionNone, kActionPress, kActionHold, kActionRelease, kActionAxis };

class GuiSystem {
public:
    GuiSystem(Runtime& rt, CanvasSystem& canvas);

    Object* controller = nullptr;  // the GUIController interaction
    float res_x = 640, res_y = 480;

    bool active() const;  // a menu is open
    void tick(float dt);
    void draw(Object* canvas);
    // Input while a menu is open; true when the menu used it.
    // `opening` is the event that just opened the menu, which the original
    // engine passed on to it as well (pages skip it: bIgnoreEscape).
    bool key_event(int key, int action, float delta, bool opening = false);
    bool key_type(int key, const std::string& unicode);
    void mouse_move(float x, float y);

    // Used by the GUI natives.
    float actual_left(Object* c);
    float actual_top(Object* c);
    float actual_width(Object* c);
    float actual_height(Object* c);
    void set_timer(Object* c, float interval, bool repeat);
    void kill_timer(Object* c);
    void initialize_controls(Object* multi);
    Object* menu_font(const std::string& name);       // a GUIFont by its KeyName
    Object* font_for(Object* gui_font);               // the Font to use at the current resolution
    Object* style(const std::string& name);           // a GUIStyles by its KeyName
    void style_draw(Object* style, int state, float l, float t, float w, float h);
    void style_draw_text(Object* style, int state, float l, float t, float w, float h, int align, const std::string& text);

    // The page's controls as an indented list: class, name, box, state and
    // caption (a testing aid).
    std::string describe(Object* page);

    // The control under a point of the active page or an open drop-down list
    // (none when no menu is open).
    Object* control_under(float x, float y);

private:
    void draw_component(Object* c);
    void draw_label_text(Object* c, Object* style, int state, float l, float t, float w, float h);
    // Controls the engine laid out and drew itself.
    void layout_native(Object* c);
    void set_box(Object* c, float l, float t, float w, float h);
    void layout_list(Object* list);
    float list_item_height(Object* list);
    void draw_slider(Object* c, int state, float l, float t, float w, float h);
    void draw_edit_box(Object* c, int state, float l, float t, float w, float h);
    void draw_list(Object* c, int state, float l, float t, float w, float h);
    Object* style_font(Object* style, int state);
    Rgba style_font_color(Object* style, int state);
    void update_bounds(Object* c);
    Object* control_at(Object* c, float x, float y);
    bool control_handles_input(Object* c);
    Object* active_page();
    bool call_bool_delegate(Object* c, const char* name, std::vector<Value> args);
    void call_delegate(Object* c, const char* name, std::vector<Value> args);
    bool has_delegate(Object* c, const char* name);
    void draw_image(Object* image, Object* tex, int image_style, int align, Rgba color, int render_style, float l,
                    float t, float w, float h, int x1, int y1, int x2, int y2);
    std::vector<Object*> sorted_controls(Object* multi);
    Value& P(Object* o, const char* name) { return rt_.prop(o, name); }

    Runtime& rt_;
    CanvasSystem& canvas_;
    Class* page_class_ = nullptr;
    Class* multi_class_ = nullptr;
    Class* image_class_ = nullptr;
    Class* label_class_ = nullptr;
    Class* button_class_ = nullptr;
    Class* gfx_button_class_ = nullptr;
    Class* component_class_ = nullptr;
    Class* combo_class_ = nullptr;
    Class* menu_option_class_ = nullptr;
    Class* list_box_base_class_ = nullptr;
    Class* vert_scroll_bar_class_ = nullptr;
    Class* slider_class_ = nullptr;
    Class* edit_box_class_ = nullptr;
    Class* list_base_class_ = nullptr;
    Class* list_class_ = nullptr;
    // Drop-down lists open on this frame: drawn after the page, over the
    // controls below them, and first in line for the mouse.
    std::vector<Object*> popups_, popups_drawn_;
    std::vector<Object*> timers_;
    Object* pressed_ = nullptr;  // control the left button went down on
};

// Natives of GUI.GUIController, GUIComponent, GUIMultiComponent, GUIStyles, GUIFont.
void register_gui_natives(Runtime& rt);

}  // namespace lapifors::vm
