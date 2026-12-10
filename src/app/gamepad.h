#pragma once

// A game controller, read through SDL's gamepad API (Xbox, PlayStation,
// Switch Pro and most others). The original game had no controller
// bindings (its User.ini binds no Joy keys), so the controller works by
// acting as the keyboard and mouse keys the game already binds:
//
//   left stick    W A S D (move, strafe)      right stick  mouse look
//   A / Cross     Space (jump)                B / Circle   Enter (use, skip cutscene)
//   Y / Triangle  Tab (map)                   X / Square   left mouse (cast)
//   right trigger left mouse (cast)           left trigger right mouse (jump)
//   LB / RB       mouse wheel (choose spell)  d-pad        arrow keys
//   Start         Escape (menu)               Back/Select  Tab (map)
//   right stick click  End (centre view)
//
// Whatever the player binds to those keys, the controller does too, and
// the game's own Game Mouse Speed and Invert Mouse apply to the right stick.
// In a menu, either stick moves the pointer, A clicks and B goes back.
// Off unless the Controller option is on.

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "vm/game_engine.h"

namespace lapifors::app {

class Gamepad {
public:
    // How far the right stick turns the view, in mouse pixels a second at
    // full tilt (the game's mouse speed scales it further).
    static constexpr float kLookRate = 8000;
    // How fast either stick moves the menu pointer, in 640x480 pixels a second.
    static constexpr float kPointerRate = 520;

    ~Gamepad() {
        if (pad_) SDL_CloseGamepad(pad_);
        if (started_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    }

    // Reads the controller once a frame and passes it on to the game.
    // `cursor_x`/`cursor_y` is the menu pointer, in the game's pixels.
    void update(vm::GameEngine& engine, bool enabled, float dt, float& cursor_x, float& cursor_y, int width, int height) {
        if (!enabled) {
            release_all(engine);
            if (pad_) SDL_CloseGamepad(pad_), pad_ = nullptr;
            return;
        }
        if (!started_) started_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
        if (!started_) return;
        SDL_UpdateGamepads();
        if (pad_ && !SDL_GamepadConnected(pad_)) {
            release_all(engine);
            SDL_CloseGamepad(pad_);
            pad_ = nullptr;
        }
        if (!pad_) {
            int count = 0;
            if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
                if (count > 0) pad_ = SDL_OpenGamepad(ids[0]);
                SDL_free(ids);
            }
            if (!pad_) return;
        }
        const bool menu = engine.gui().active();
        // Nothing held carries over from the game into a menu, or back; a
        // button still held from before (Start that opened the menu) counts
        // only once it is let go and pressed again.
        const bool switched = menu != in_menu_;
        if (switched) {
            release_all(engine);
            in_menu_ = menu;
        }
        const float lx = axis(SDL_GAMEPAD_AXIS_LEFTX), ly = axis(SDL_GAMEPAD_AXIS_LEFTY);
        const float rx = axis(SDL_GAMEPAD_AXIS_RIGHTX), ry = axis(SDL_GAMEPAD_AXIS_RIGHTY);
        const bool rt = axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 0.5f, lt = axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 0.5f;
        const auto button = [&](SDL_GamepadButton b) { return SDL_GetGamepadButton(pad_, b); };
        std::vector<int> want;  // keys that should be down now
        if (menu) {
            // Either stick moves the pointer; A clicks, B and Start go back.
            const auto [mx, my] = stick(lx, ly);
            const auto [nx, ny] = stick(rx, ry);
            const float px = std::clamp(mx + nx, -1.0f, 1.0f), py = std::clamp(my + ny, -1.0f, 1.0f);
            if (px != 0 || py != 0) {
                cursor_x = std::clamp(cursor_x + px * kPointerRate * dt * static_cast<float>(width) / 640, 0.0f,
                                      static_cast<float>(width - 1));
                cursor_y = std::clamp(cursor_y + py * kPointerRate * dt * static_cast<float>(height) / 480, 0.0f,
                                      static_cast<float>(height - 1));
                engine.mouse_move(cursor_x, cursor_y);
            }
            if (button(SDL_GAMEPAD_BUTTON_SOUTH) || rt) want.push_back(kLeftMouse);
            if (button(SDL_GAMEPAD_BUTTON_EAST) || button(SDL_GAMEPAD_BUTTON_START)) want.push_back(kEscape);
        } else {
            const auto [mx, my] = stick(lx, ly);
            constexpr float kPress = 0.38f;  // of a stick's reach past its dead zone, per direction
            if (my < -kPress) want.push_back('W');
            if (my > kPress) want.push_back('S');
            if (mx < -kPress) want.push_back('A');
            if (mx > kPress) want.push_back('D');
            const auto [vx, vy] = stick(rx, ry);
            if (vx != 0 || vy != 0) {
                // Squared, so small movements aim finely and full tilt turns quickly.
                const float sx = vx * std::abs(vx) * kLookRate * dt, sy = vy * std::abs(vy) * kLookRate * dt;
                engine.mouse_look(sx, sy);
            }
            if (button(SDL_GAMEPAD_BUTTON_SOUTH)) want.push_back(kSpace);
            if (button(SDL_GAMEPAD_BUTTON_EAST)) want.push_back(kEnter);
            if (button(SDL_GAMEPAD_BUTTON_WEST) || rt) want.push_back(kLeftMouse);
            if (lt) want.push_back(kRightMouse);
            if (button(SDL_GAMEPAD_BUTTON_NORTH) || button(SDL_GAMEPAD_BUTTON_BACK)) want.push_back(kTab);
            if (button(SDL_GAMEPAD_BUTTON_START)) want.push_back(kEscape);
            if (button(SDL_GAMEPAD_BUTTON_RIGHT_STICK)) want.push_back(kEnd);
            if (button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) want.push_back(kWheelDown);
            if (button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) want.push_back(kWheelUp);
        }
        if (button(SDL_GAMEPAD_BUTTON_DPAD_UP)) want.push_back(kUp);
        if (button(SDL_GAMEPAD_BUTTON_DPAD_DOWN)) want.push_back(kDown);
        if (button(SDL_GAMEPAD_BUTTON_DPAD_LEFT)) want.push_back(kLeft);
        if (button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) want.push_back(kRight);
        if (switched) {
            down_ = want;
            return;
        }
        // Keys let go, then keys newly pressed. The mouse wheel has no
        // "held": a shoulder press is one wheel click.
        for (int key : std::vector<int>(down_))
            if (std::find(want.begin(), want.end(), key) == want.end()) {
                if (key != kWheelUp && key != kWheelDown) engine.key_event(key, kRelease);
                down_.erase(std::find(down_.begin(), down_.end(), key));
            }
        for (int key : want)
            if (std::find(down_.begin(), down_.end(), key) == down_.end()) {
                if (key == kLeftMouse && menu) engine.mouse_move(cursor_x, cursor_y);
                engine.key_event(key, kPressAction);
                if (key == kWheelUp || key == kWheelDown) engine.key_event(key, kRelease);
                down_.push_back(key);
            }
    }

    bool connected() const { return pad_ != nullptr; }

private:
    // EInputKey values (the same as Windows virtual key codes).
    static constexpr int kLeftMouse = 0x01, kRightMouse = 0x02, kTab = 0x09, kEnter = 0x0D, kEscape = 0x1B,
                         kSpace = 0x20, kEnd = 0x23, kLeft = 0x25, kUp = 0x26, kRight = 0x27, kDown = 0x28,
                         kWheelUp = 0xEC, kWheelDown = 0xED;
    static constexpr int kPressAction = 1, kRelease = 3;  // IST_Press, IST_Release

    SDL_Gamepad* pad_ = nullptr;
    bool started_ = false;
    bool in_menu_ = false;
    std::vector<int> down_;

    float axis(SDL_GamepadAxis a) const {
        return static_cast<float>(SDL_GetGamepadAxis(pad_, a)) / 32767.0f;
    }

    // A stick's position past a round dead zone, rescaled to reach 1 again.
    static std::pair<float, float> stick(float x, float y) {
        constexpr float kDead = 0.2f;
        const float len = std::sqrt(x * x + y * y);
        if (len <= kDead) return {0, 0};
        const float scale = std::min(1.0f, (len - kDead) / (1 - kDead)) / len;
        return {x * scale, y * scale};
    }

    void release_all(vm::GameEngine& engine) {
        for (int key : down_)
            if (key != kWheelUp && key != kWheelDown) engine.key_event(key, kRelease);
        down_.clear();
    }
};

}  // namespace lapifors::app
