// Lapifors' own options in the game's Options pages (see enhanced_options.h).
//
// The game's option pages (HGame.Tab_Options and its tabs) lay out a grid of
// three columns and four rows: OptionLabel[i] (lbl0..lbl11) sits at
// ControlLoc[2i] and its control at ControlLoc[2i + 1]. Each tab leaves
// some places empty. After a tab's own InitComponent, Lapifors fills empty
// places with controls of the same classes the tab uses, so they look and
// behave like the game's. A change to one of them reaches the tab's OnChange
// handler like any other; Lapifors takes it there before the script sees it.

#include "vm/enhanced_options.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <regex>

#include "vm/names.h"

namespace lapifors::vm {

namespace {

constexpr const char* kSection = "Lapifors.Enhanced";

bool kind_copies(PropKind k) {
    switch (k) {
        case PropKind::Byte: case PropKind::Int: case PropKind::Bool: case PropKind::Float:
        case PropKind::Name: case PropKind::String: case PropKind::Struct:
            return true;
        default:
            return false;
    }
}

}  // namespace

EnhancedOptions::EnhancedOptions(Runtime& rt) : rt_(rt) {
    load();
    // Advanced: World Detail, Character Detail, Object Detail, Shadows and
    // Dynamic Lighting use labels 0, 1, 4, 5 and 8.
    rows_ = {
        {"FrameRateLimit", "Frame Rate", "How many frames a second are drawn. The game itself always runs at 60, as the original did.",
         Row::Combo, {{"60 (original)", 60}, {"75", 75}, {"90", 90}, {"120", 120}, {"144", 144}, {"165", 165}, {"240", 240}, {"Unlimited", 0}},
         0, 0, 2, "Tab_OptionsAdvanced"},
        {"VSync", "Vertical Sync", "Wait for the screen before showing a frame (as the original did).", Row::Check, {}, 0, 1, 3, "Tab_OptionsAdvanced"},
        {"FieldOfView", "Field of View", "How wide the view is outside cutscenes. 90 is the game's own.", Row::Slider, {}, 80, 120, 6, "Tab_OptionsAdvanced"},
        {"Anisotropy", "Texture Filtering", "Sharper textures on floors and walls seen at an angle.", Row::Combo,
         {{"Original", 1}, {"2x Anisotropic", 2}, {"4x Anisotropic", 4}, {"8x Anisotropic", 8}, {"16x Anisotropic", 16}}, 0, 0, 7, "Tab_OptionsAdvanced"},
        {"AntiAliasing", "Anti-aliasing", "Smooths jagged edges. Higher settings cost more GPU time.", Row::Combo,
         {{"Off (original)", 1}, {"2x MSAA", 2}, {"4x MSAA", 4}, {"8x MSAA", 8}}, 0, 0, 9, "Tab_OptionsAdvanced"},
        {"Controller", "", "Play with a game controller: the left stick moves, the right stick looks, A jumps, the right trigger casts, B uses, Y opens the map and Start the menu.",
         Row::Check, {}, 0, 1, 11, "Tab_OptionsAdvanced"},
        {"SpellCursor", "Spell Cursor", "The spell cursor turns from yellow to orange when it reaches something in range. Blue is easier to tell apart with red-green colour blindness.",
         Row::Combo, {{"Original", 0}, {"Colour-blind (blue)", 1}}, 0, 0, 10, "Tab_OptionsAdvanced"},
    };
    for (Row& row : rows_) {
        if (row.key == "Controller") {
            row.caption = rt_.localize("All", "optionsmenu_17", "HPMenu");  // "Enable Joystick": the game's own, unused, label
            if (row.caption.empty() || row.caption.find('?') == 0) row.caption = "Enable Joystick";
        }
    }
    // Sound & Video: Gamma, Brightness, Contrast, Resolution, Colour Depth,
    // Music Volume, Effects Volume and Reverse Stereo use labels 0, 1, 2, 4,
    // 5, 8, 9 and 10 (the credits button sits in place 3).
    Row voice{"VoiceVolume", "", "Changes the volume of all in game voice messages.", Row::Slider, {}, 0, 100, 11, "Tab_OptionsSoundVid"};
    voice.caption = rt_.localize("All", "optionsmenu_36", "HPMenu");  // "Voice Volume": the game's own, unused, label
    if (voice.caption.empty() || voice.caption.find('?') == 0) voice.caption = "Voice Volume";
    rows_.push_back(voice);
    rows_.push_back({"QuickSave", "Quick Save", "F5 saves the game wherever you are and F8 loads it again. The original saves only at save books.",
                     Row::Check, {}, 0, 1, 7, "Tab_OptionsSoundVid"});
    rows_.push_back({"Subtitles", "Subtitles", "Which spoken lines show their words on screen.", Row::Combo,
                     {{"Cutscenes (original)", 0}, {"All speech", 1}}, 0, 0, 6, "Tab_OptionsSoundVid"});
    // The spell cursor's sparkles are yellow, and turn orange-red while its
    // trace reaches something in range (SpellCursorEmitter.DoHitSomething,
    // each tick). With the colour-blind option that look uses the game's own
    // blue-violet sparkle instead.
    rt_.register_script_after("SpellCursorEmitter", "DoHitSomething", [this](Frame&, Object* self, std::vector<Value*>& args, Value&) {
        if (settings.spell_cursor == 0 || args.empty() || !args[0]->as_bool()) return;
        const Value& emitters = rt_.prop(self, "Emitters");
        if (emitters.elems.empty() || !emitters.elems[0].o) return;
        if (!on_target_texture_)
            on_target_texture_ = rt_.load_object("HP_FX.Particles.Sparkle_4", rt_.find_class("Engine", "Texture"));
        if (on_target_texture_) rt_.prop(emitters.elems[0].o, "Texture") = Value::object(on_target_texture_);
    });
    rt_.localize_filter = [this](std::string& text) {
        if (controller_prompts) controller_text(text);
    };
    for (const auto& [tab, handler] : {std::pair<const char*, const char*>{"Tab_OptionsAdvanced", "TabOptionsAdv_OnChange"},
                                       {"Tab_OptionsSoundVid", "TabOptions_OnChange"}}) {
        const std::string page_class = tab;
        rt_.register_script_after(tab, "InitComponent", [this, page_class](Frame&, Object* self, std::vector<Value*>&, Value&) {
            add_rows(self, page_class);
        });
        rt_.register_script_before(tab, handler, [this](Frame&, Object*, std::vector<Value*>& args, Value&) {
            return !args.empty() && control_changed(args[0]->o);
        });
    }
}

// The game's hints name keys and mouse buttons ("Hold down the LEFT MOUSE
// BUTTON and aim your wand by moving the MOUSE"). With a controller in use
// they name the buttons that stand for those keys (src/app/gamepad.h).
// Only whole phrases that name a control are changed, so key names on
// their own (the Input tab's "Spacebar") and words like "Invert Mouse" stay.
void EnhancedOptions::controller_text(std::string& text) {
    static const std::vector<std::pair<std::regex, std::string>> kRules = [] {
        const auto icase = std::regex::icase | std::regex::ECMAScript;
        std::vector<std::pair<std::regex, std::string>> r;
        for (const auto& [from, to] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"CONTROL key or RIGHT mouse button", "A BUTTON"},
                 {"UP arrow or the W key", "LEFT STICK UP"},
                 {"DOWN arrow or S key", "LEFT STICK DOWN"},
                 {"LEFT MOUSE BUTTON", "RIGHT TRIGGER"},
                 {"RIGHT MOUSE BUTTON", "A BUTTON"},  // jump or flap: Space does what the right button does
                 {"MOUSE BUTTON", "TRIGGER"},
                 {"FORWARD ARROW key", "LEFT STICK UP"},
                 {"\\bUP arrow", "LEFT STICK UP"},
                 {"\\bDOWN arrow", "LEFT STICK DOWN"},
                 {"ARROW keys", "LEFT STICK"},
                 {"\\bthe MOUSE\\b", "the RIGHT STICK"},
                 {"ENTER key", "B BUTTON"},
                 {"TAB key on your keyboard", "Y BUTTON"},
                 {"TAB key", "Y BUTTON"},
                 {"\\bthe SPACEBAR\\b", "the A BUTTON"},
             })
            r.emplace_back(std::regex(from, icase), to);
        return r;
    }();
    for (const auto& [re, to] : kRules) text = std::regex_replace(text, re, to);
}

void EnhancedOptions::load() {
    unreal::IniFile& ini = rt_.config("User");
    const auto num = [&](const char* key, int fallback) {
        const auto v = ini.get(kSection, key);
        if (!v || v->empty()) return fallback;
        if (v->size() == 4 && (*v)[0] == 'T') return 1;   // True
        if (v->size() == 5 && (*v)[0] == 'F') return 0;   // False
        return std::atoi(v->c_str());
    };
    settings.frame_rate_limit = std::max(0, num("FrameRateLimit", 60));
    settings.vsync = num("VSync", 1) != 0;
    settings.fov = static_cast<float>(std::clamp(num("FieldOfView", 90), 80, 120));
    settings.anisotropy = std::clamp(num("Anisotropy", 1), 1, 16);
    settings.msaa = std::clamp(num("AntiAliasing", 1), 1, 8);
    settings.voice_volume = std::clamp(num("VoiceVolume", 100), 0, 100);
    settings.subtitles_all = num("Subtitles", 0) != 0;
    settings.spell_cursor = std::clamp(num("SpellCursor", 0), 0, 1);
    settings.controller = num("Controller", 0) != 0;
    settings.quick_save = num("QuickSave", 0) != 0;
}

int EnhancedOptions::value_of(const Row& row) const {
    if (row.key == "FrameRateLimit") return settings.frame_rate_limit;
    if (row.key == "VSync") return settings.vsync ? 1 : 0;
    if (row.key == "FieldOfView") return static_cast<int>(std::lround(settings.fov));
    if (row.key == "Anisotropy") return settings.anisotropy;
    if (row.key == "AntiAliasing") return settings.msaa;
    if (row.key == "VoiceVolume") return settings.voice_volume;
    if (row.key == "Subtitles") return settings.subtitles_all ? 1 : 0;
    if (row.key == "SpellCursor") return settings.spell_cursor;
    if (row.key == "Controller") return settings.controller ? 1 : 0;
    if (row.key == "QuickSave") return settings.quick_save ? 1 : 0;
    return 0;
}

void EnhancedOptions::store(const Row& row, int value) {
    if (row.key == "FrameRateLimit") settings.frame_rate_limit = std::max(0, value);
    else if (row.key == "VSync") settings.vsync = value != 0;
    else if (row.key == "FieldOfView") settings.fov = static_cast<float>(std::clamp(value, 80, 120));
    else if (row.key == "Anisotropy") settings.anisotropy = std::clamp(value, 1, 16);
    else if (row.key == "AntiAliasing") settings.msaa = std::clamp(value, 1, 8);
    else if (row.key == "VoiceVolume") settings.voice_volume = std::clamp(value, 0, 100);
    else if (row.key == "Subtitles") settings.subtitles_all = value != 0;
    else if (row.key == "SpellCursor") settings.spell_cursor = std::clamp(value, 0, 1);
    else if (row.key == "Controller") settings.controller = value != 0;
    else if (row.key == "QuickSave") settings.quick_save = value != 0;
    else return;
    ++settings.serial;
    rt_.set_setting("User", kSection, row.key, row.kind == Row::Check ? (value ? "True" : "False") : std::to_string(value));
    if (on_change) on_change(row.key);
}

bool EnhancedOptions::set(const std::string& key, const std::string& value) {
    for (const Row& row : rows_)
        if (row.key == key) {
            int v = std::atoi(value.c_str());
            if (value == "True" || value == "true") v = 1;
            store(row, v);
            return true;
        }
    return false;
}

std::string EnhancedOptions::describe() const {
    std::string out;
    for (const Row& row : rows_) out += row.key + "=" + std::to_string(value_of(row)) + " ";
    return out;
}

void EnhancedOptions::add_rows(Object* page, const std::string& page_class) {
    if (!page || name_text(page->cls->name) != page_class) return;
    for (const Row& row : rows_) {
        if (row.tab != page_class) continue;
        // Only a place the tab left empty.
        Object* label = rt_.prop(page, "lbl" + std::to_string(row.label)).o;
        if (!label || !rt_.prop(label, "Caption").s.empty()) continue;
        if (Object* c = add_control(page, row)) {
            rt_.prop(label, "Caption") = Value::string(row.caption);
            controls_[c] = &row;
            show_value(c, row);
        }
    }
}

Object* EnhancedOptions::add_control(Object* page, const Row& row) {
    // A control of the kind the game's own tabs use, styled like them: a
    // combo box or check box copied from one on the page, or a slider.
    Object* combo_template = rt_.prop(page, "cbWorldDetail").o;
    Object* check_template = rt_.prop(page, "ckbDynamicLighting").o;
    if (!combo_template) combo_template = rt_.prop(page, "cbResolution").o;
    if (!check_template) check_template = rt_.prop(page, "ckbReverseStereo").o;
    Object* slider_template = rt_.prop(page, "sldEffectsVolume").o;
    Object* tmpl = row.kind == Row::Combo ? combo_template : row.kind == Row::Check ? check_template : slider_template;
    Class* cls = tmpl ? tmpl->cls : rt_.find_class("GUI", "GUISlider");
    if (!cls) return nullptr;
    Object* c = rt_.new_object(cls, page);
    if (!c) return nullptr;
    if (tmpl) {
        for (Property* p : cls->properties) {
            const std::string_view name = name_text(p->name);
            const bool change = name == "__OnChange__Delegate";
            if (!change && (!kind_copies(p->kind) || name == "IniOption" || name == "IniDefault" || name == "Hint")) continue;
            for (int i = 0; i < p->array_dim; ++i) rt_.property_ref(c, *p, i) = rt_.property_ref(tmpl, *p, i);
        }
    }
    if (row.kind == Row::Slider) {
        rt_.prop(c, "MinValue") = Value::flt(row.min);
        rt_.prop(c, "MaxValue") = Value::flt(row.max);
        rt_.prop(c, "bIntSlider") = Value::boolean(true);
    }
    if (!tmpl) {
        rt_.prop(c, "StyleName") = Value::string("HPOptSlider");  // as the Sound & Video sliders
        rt_.prop(c, "ButtonStyleName") = Value::string("HPOptSliderButton");
        if (combo_template) rt_.prop(c, "__OnChange__Delegate") = rt_.prop(combo_template, "__OnChange__Delegate");
    }
    rt_.prop(c, "Hint") = Value::string(row.hint);
    rt_.prop(page, "Controls").elems.push_back(Value::object(c));
    rt_.call(c, "InitComponent", {rt_.prop(page, "Controller"), Value::object(page)});
    // Its place in the grid, as the tab places its own.
    const float label_w = rt_.prop(page, "LABEL_W").as_float(), label_h = rt_.prop(page, "LABEL_H").as_float();
    float x = 0, y = 0;
    if (Property* loc = page->cls->find_property(intern("ControlLoc"))) {
        const Value& at = rt_.property_ref(page, *loc, 2 * row.label + 1);
        if (at.elems.size() >= 2) x = at.elems[0].as_float(), y = at.elems[1].as_float();
    }
    if (row.kind == Row::Check) {
        const float w = 32.0f / 800.0f;
        rt_.prop(c, "WinWidth") = Value::flt(w);
        rt_.prop(c, "WinHeight") = Value::flt(32.0f / 600.0f);
        rt_.prop(c, "WinLeft") = Value::flt(x + (label_w - w) * 0.5f);
    } else {
        rt_.prop(c, "WinWidth") = Value::flt(label_w);
        rt_.prop(c, "WinHeight") = Value::flt(label_h);
        rt_.prop(c, "WinLeft") = Value::flt(x);
    }
    rt_.prop(c, "WinTop") = Value::flt(y);
    if (row.kind == Row::Combo) {
        for (const Choice& ch : row.choices) rt_.call(c, "AddItem", {Value::string(ch.text)});
        rt_.prop(c, "bReadOnly") = Value::boolean(true);
    }
    return c;
}

void EnhancedOptions::show_value(Object* c, const Row& row) {
    // Setting the control's value sends OnChange: not a change by the player.
    showing_ = true;
    struct Done {
        bool& f;
        ~Done() { f = false; }
    } done{showing_};
    const int v = value_of(row);
    switch (row.kind) {
        case Row::Combo: {
            std::string text = row.choices.empty() ? std::string() : row.choices.front().text;
            for (const Choice& ch : row.choices)
                if (ch.value == v) text = ch.text;
            rt_.call(c, "SetText", {Value::string(text)});
            break;
        }
        case Row::Check: rt_.call(c, "Checked", {Value::boolean(v != 0)}); break;
        case Row::Slider: rt_.prop(c, "Value") = Value::flt(static_cast<float>(v)); break;
    }
}

bool EnhancedOptions::control_changed(Object* c) {
    auto it = controls_.find(c);
    if (it == controls_.end()) return false;
    if (showing_) return true;
    const Row& row = *it->second;
    switch (row.kind) {
        case Row::Combo: {
            const std::string text = rt_.call(c, "GetText", {}).s;
            for (const Choice& ch : row.choices)
                if (ch.text == text) store(row, ch.value);
            break;
        }
        case Row::Check: store(row, rt_.call(c, "IsChecked", {}).as_bool() ? 1 : 0); break;
        case Row::Slider: store(row, static_cast<int>(std::lround(rt_.prop(c, "Value").as_float()))); break;
    }
    return true;
}

}  // namespace lapifors::vm
