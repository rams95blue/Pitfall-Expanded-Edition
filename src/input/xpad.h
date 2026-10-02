// Native XInput (Xbox-style) controller support.
//
// The game only knows DirectInput joysticks (gp0_* mapping from the original launcher), where an
// Xbox pad shows up with both triggers on one axis and no sensible defaults. With XInput enabled
// ptlefix reads the pad itself, writes the game's controller state (buttons + sticks) after
// PCController_Update and hides the DirectInput pad so nothing is doubled. The right stick
// turns the camera (same path as mouse look); the d-pad selects items.
#pragma once
#include <cstdint>

namespace xpad {

enum Button {
    A, B, X, Y, LB, RB, LT, RT, Back, Start, LS, RS, DUp, DDown, DLeft, DRight, kButtons
};

// Game actions a pad button can trigger.
enum Action {
    None, Jump, Crouch, Strike, Run, Look, Sneak, LookLeft, LookRight, Pause, Extra100, ToggleItem,
    Extra400, ItemUp, ItemDown, ItemLeft, ItemRight, kActions
};

extern int g_map[kButtons];  // Button -> Action

const char* ButtonName(int b);
const char* ActionName(int a);
int ActionFromName(const char* s);
void DefaultMap();

bool Connected();                       // a pad was seen on the last poll
void Apply(void* controller);           // after PCController_Update: write buttons/sticks
void CameraStick(float* x, float* y);   // right stick, deadzoned, -1..1 (0 when disabled)

}  // namespace xpad
