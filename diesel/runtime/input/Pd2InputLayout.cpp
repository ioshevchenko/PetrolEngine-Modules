#include "Pd2InputLayout.hpp"

#include <memory>
#include <utility>

#include "SDL3/SDL_gamepad.h"

namespace diesel {
    input::InputLayout makePd2InputLayout() {
        input::InputLayout layout;

        layout.keyboard.type = "win32_keyboard";
        layout.keyboard.scancodeNameAliases = {
            {"return", "enter"},
            {"escape", "esc"},
            {"pageup", "page up"},
            {"pagedown", "page down"},
        };

        layout.mouse.type = "win32_mouse";
        // SDL_BUTTON_LEFT=1 -> "mouse 0", SDL_BUTTON_MIDDLE=2 -> "mouse 2",
        // SDL_BUTTON_RIGHT=3 -> "mouse 1", X1/X2 -> 3/4.
        layout.mouse.sdlButtonToLogical = {-1, 0, 2, 1, 3, 4};
        layout.mouse.wheelUpIndex = 8;
        layout.mouse.wheelDownIndex = 9;
        layout.mouse.wheelUpName = "mouse wheel up";
        layout.mouse.wheelDownName = "mouse wheel down";
        layout.mouse.buttonNamePrefix = "mouse ";
        layout.mouse.axisName = "mouse";
        layout.mouse.buttonCount = 10;
        layout.mouse.axisCount = 3;

        layout.gamepad.type = "xbox_controller";
        // Each physical SDL button maps to its Diesel/PD2 name, an optional alias (the shoulders
        // are referenced as both "left"/"right" and "left_shoulder"/"right_shoulder"), and an
        // optional numeric index alias used by some controller_settings connections.
        layout.gamepad.buttons = {
            {SDL_GAMEPAD_BUTTON_SOUTH,          "a",           {},                 "2"},
            {SDL_GAMEPAD_BUTTON_EAST,           "b",           {},                 "1"},
            {SDL_GAMEPAD_BUTTON_WEST,           "x",           {},                 "0"},
            {SDL_GAMEPAD_BUTTON_NORTH,          "y",           {},                 "3"},
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,  "left",        "left_shoulder",    "4"},
            {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "right",       "right_shoulder",   "5"},
            {SDL_GAMEPAD_BUTTON_START,          "start",       {},                 "8"},
            {SDL_GAMEPAD_BUTTON_BACK,           "back",        {},                 "9"},
            {SDL_GAMEPAD_BUTTON_LEFT_STICK,     "left_thumb",  {},                 "10"},
            {SDL_GAMEPAD_BUTTON_RIGHT_STICK,    "right_thumb", {},                 "11"},
            {SDL_GAMEPAD_BUTTON_DPAD_UP,        "d_up",        {},                 {}},
            {SDL_GAMEPAD_BUTTON_DPAD_DOWN,      "d_down",      {},                 {}},
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT,      "d_left",      {},                 {}},
            {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,     "d_right",     {},                 {}},
        };
        layout.gamepad.leftTrigger = {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, "left_trigger", "6"};
        layout.gamepad.rightTrigger = {SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, "right_trigger", "7"};
        // The gamepad wrapper reads the sticks as "direction" (left) / "rotation" (right).
        layout.gamepad.leftStickAxis = "direction";
        layout.gamepad.rightStickAxis = "rotation";
        layout.gamepad.povAxis = "pov_0";
        layout.gamepad.buttonCount = 16;
        layout.gamepad.axisCount = 2;

        return layout;
    }

    void registerPd2InputLayout() {
        input::setActiveInputLayout(std::make_shared<input::InputLayout>(makePd2InputLayout()));
    }
}
