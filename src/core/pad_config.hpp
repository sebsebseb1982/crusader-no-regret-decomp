#pragma once
// Game controller settings (port addition, the original has no gamepad): what
// each button does, and the right stick's response. Stored in CRUSADER.CFG
// (game_config.hpp), read by the SDL layer (platform/sdl_gamepad.hpp) and
// edited by the controller screen (engine/ui/gamepad_screen.hpp).
//
// An action is a key of the original controls: the gamepad sends it as the
// keyboard would, so the engine needs nothing more.

#include <array>
#include <cstdint>

namespace crusader {

struct PadAction {
    const char* label;         // shown by the screen (English, translated by tr)
    std::uint8_t scancode;     // PC set 1; 0 for "none"
    bool extended;
    std::uint8_t ascii;
    std::uint8_t modifier = 0;  // scancode of a key held with it (Ctrl 0x1D, Alt 0x38, Shift 0x2A)
};

// The moves are the original's key combinations (docs/animation.md): Ctrl +
// left / right roll, Alt + left / right step aside, Ctrl + down kneels or
// stands, Shift + up runs.
enum PadActionId : int {
    kPadNone, kPadFire, kPadRun, kPadRollLeft, kPadRollRight, kPadStepLeft, kPadStepRight, kPadCrouch,
    kPadShift, kPadPrevWeapon, kPadNextWeapon, kPadPrevItem, kPadNextItem, kPadUseItem, kPadMedkit,
    kPadJump, kPadMenu, kPadConfirm, kPadSelect,
    // The plain arrows, so that any direction can be moved to any input (appended: CRUSADER.CFG stores indices).
    kPadForward, kPadBackward, kPadTurnLeft, kPadTurnRight,
    // Port addition: L, the Silencer's lamp with the 3D lighting (GameConfig::flashlight).
    kPadFlashlight,
    // B, the detpacs set off (No Remorse issue #44).
    kPadDetonate,
    // Ctrl and Alt alone, held like SHIFT: with the d-pad's arrows they make
    // the original's moves, as a Gravis GamePad's button did (No Remorse issue #60).
    kPadCtrl, kPadAlt,
    kPadActionCount,
};

constexpr std::uint8_t kScShift = 0x2A, kScCtrl = 0x1D, kScAlt = 0x38;

constexpr std::array<PadAction, kPadActionCount> kPadActions = {{
    {"NONE", 0, false, 0},
    {"FIRE", 0x39, false, ' '},
    {"RUN", 0x48, true, 0, kScShift},
    {"ROLL LEFT", 0x4B, true, 0, kScCtrl},
    {"ROLL RIGHT", 0x4D, true, 0, kScCtrl},
    {"STEP LEFT", 0x4B, true, 0, kScAlt},
    {"STEP RIGHT", 0x4D, true, 0, kScAlt},
    {"KNEEL OR STAND", 0x50, true, 0, kScCtrl},
    {"SHIFT", 0x2A, false, 0},
    {"PREVIOUS WEAPON", 0x10, false, 'q'},
    {"NEXT WEAPON", 0x11, false, 'w'},
    {"PREVIOUS ITEM", 0x17, false, 'i'},
    {"NEXT ITEM", 0x18, false, 'o'},
    {"USE ITEM", 0x16, false, 'u'},
    {"MEDICAL KIT", 0x32, false, 'm'},
    {"JUMP", 0x0F, false, '\t'},
    {"MENU", 0x01, false, 27},
    {"ENTER", 0x1C, false, '\r'},
    {"SELECT OBJECT", 0x1F, false, 's'},  // S: the selection mode, then the next object
    {"MOVE FORWARD", 0x48, true, 0},
    {"MOVE BACKWARD", 0x50, true, 0},
    {"TURN LEFT", 0x4B, true, 0},
    {"TURN RIGHT", 0x4D, true, 0},
    {"FLASHLIGHT", 0x26, false, 'l'},
    {"DETONATE BOMB", 0x30, false, 'b'},
    {"CTRL", kScCtrl, false, 0},
    {"ALT", kScAlt, false, 0},
}};

// The inputs of the controller, in the order of PadSettings::buttons: the
// buttons and triggers, then the four directions (up, down, left, right) of the
// left stick, of the right stick and of the d-pad.
enum PadButton : int {
    kPadA, kPadB, kPadX, kPadY, kPadLeftBumper, kPadRightBumper, kPadLeftTrigger, kPadRightTrigger,
    kPadLeftStick, kPadRightStick, kPadStart, kPadBack,
    kPadLeftStickUp, kPadLeftStickDown, kPadLeftStickLeft, kPadLeftStickRight,
    kPadRightStickUp, kPadRightStickDown, kPadRightStickLeft, kPadRightStickRight,
    kPadDpadUp, kPadDpadDown, kPadDpadLeft, kPadDpadRight,
    kPadButtonCount,
};
constexpr int kPadFirstDirection = kPadLeftStickUp;

// A direction bound to this keeps its role: arrow key (left stick, d-pad) or
// mouse motion (right stick). A button bound to kPadNone does nothing.
constexpr int kPadDefaultRole = -1;

// How the screen names each input (English, translated by tr).
constexpr std::array<const char*, kPadButtonCount> kPadButtonLabels = {
    "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "LEFT STICK CLICK", "RIGHT STICK CLICK", "START", "SELECT",
    "L STICK UP", "L STICK DOWN", "L STICK LEFT", "L STICK RIGHT",
    "R STICK UP", "R STICK DOWN", "R STICK LEFT", "R STICK RIGHT",
    "D-PAD UP", "D-PAD DOWN", "D-PAD LEFT", "D-PAD RIGHT",
};

struct PadSettings {
    static constexpr int kAimLevels = 5;       // right stick speed, 1..5
    static constexpr int kDeadZoneLevels = 5;  // right stick dead zone, 0..4
    static constexpr int kDefaultAim = 3;
    static constexpr int kDefaultDeadZone = 2;
    // Pixels per second at full tilt, and the dead zone (of 32767), by level.
    static constexpr std::array<int, kAimLevels> kAimSpeeds = {300, 450, 700, 950, 1250};
    static constexpr std::array<int, kDeadZoneLevels> kDeadZones = {3000, 5000, 7000, 10000, 13000};

// @orig none: port-only gamepad settings
    
    static constexpr std::array<int, kPadButtonCount> default_buttons() {
        std::array<int, kPadButtonCount> b{};
        for (int& a : b) a = kPadDefaultRole;
        b[kPadA] = kPadSelect;
        b[kPadB] = kPadJump;
        b[kPadX] = kPadConfirm;
        b[kPadY] = kPadNextWeapon;
        b[kPadLeftBumper] = kPadRollLeft;
        b[kPadRightBumper] = kPadRollRight;
        b[kPadLeftTrigger] = kPadDetonate;
        b[kPadRightTrigger] = kPadFire;
        b[kPadLeftStick] = kPadRun;
        b[kPadRightStick] = kPadCrouch;
        b[kPadStart] = kPadMenu;
        b[kPadBack] = kPadFlashlight;
        // Left stick: forward / backward, step aside left / right. Right stick
        // left / right turn (so it no longer moves the mouse sideways), up / down
        // keep the aim; the d-pad uses the inventory and the medkit.
        b[kPadLeftStickUp] = kPadForward;
        b[kPadLeftStickDown] = kPadBackward;
        b[kPadLeftStickLeft] = kPadStepLeft;
        b[kPadLeftStickRight] = kPadStepRight;
        b[kPadRightStickLeft] = kPadTurnLeft;
        b[kPadRightStickRight] = kPadTurnRight;
        b[kPadDpadUp] = kPadUseItem;
        b[kPadDpadDown] = kPadMedkit;
        b[kPadDpadLeft] = kPadPrevItem;
        b[kPadDpadRight] = kPadNextItem;
        return b;
    }
    // The preset "GRAVIS GAMEPAD" (No Remorse issue #60): No Regret's own
    // driver for that pad (13A8:0168, its table DS:6986, the button1= ...
    // lines of CRUSADER.CFG) moved with the d-pad's arrows and gave its four
    // buttons, in the order of their bits: fire (Space), next weapon (W),
    // select (S) and Ctrl held (with the arrows: roll, kneel). Here they are
    // A, B, X, Y, in SDL's order. Two buttons together sent O (1+2), M (1 and
    // the third), U (2 and the fourth) and E, the energy cube (the last two);
    // next item and use item go on the shoulders, the medkit on Select. That
    // driver had no Alt nor Shift: ALT and SHIFT go on the triggers, so that
    // the d-pad steps aside and runs too. The sticks keep their defaults for
    // a controller that has them.
// @orig none: port-only gamepad settings (the layout of 13A8:0168's Gravis table)
    static constexpr std::array<int, kPadButtonCount> gravis_buttons() {
        std::array<int, kPadButtonCount> b = default_buttons();
        b[kPadA] = kPadFire;
        b[kPadB] = kPadNextWeapon;
        b[kPadX] = kPadSelect;
        b[kPadY] = kPadCtrl;
        b[kPadLeftBumper] = kPadNextItem;
        b[kPadRightBumper] = kPadUseItem;
        b[kPadLeftTrigger] = kPadAlt;
        b[kPadRightTrigger] = kPadShift;
        b[kPadLeftStick] = kPadDetonate;
        b[kPadRightStick] = kPadFlashlight;
        b[kPadBack] = kPadMedkit;
        for (int d = kPadDpadUp; d <= kPadDpadRight; ++d) b[d] = kPadDefaultRole;
        return b;
    }
    // The action (PadActionId) of each input, or kPadDefaultRole.
    std::array<int, kPadButtonCount> buttons = default_buttons();
    int aim = kDefaultAim;            // 1..kAimLevels
    int dead_zone = kDefaultDeadZone;  // 0..kDeadZoneLevels - 1

    // The input bound to `action`, or -1.
// @orig none: port-only gamepad settings
    
    int button_of(int action) const {
        for (int b = 0; b < kPadButtonCount; ++b) {
            if (buttons[b] == action) return b;
        }
        return -1;
    }
    // Binds `action` to `button`: the input's previous action is unbound, and
    // so is the input `action` was on (an action has one input).
    void assign(int button, int action) {
        unbind(action);
        buttons[button] = action;
    }
    // Takes `action` off its input: a button then does nothing, a direction
    // goes back to its role.
    void unbind(int action) {
        for (int b = 0; b < kPadButtonCount; ++b) {
            if (buttons[b] == action) buttons[b] = b >= kPadFirstDirection ? kPadDefaultRole : kPadNone;
        }
    }

    bool is_default() const {
        const PadSettings d;
        return buttons == d.buttons && aim == d.aim && dead_zone == d.dead_zone;
    }
};

}  // namespace crusader
