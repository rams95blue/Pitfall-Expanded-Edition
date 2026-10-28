#pragma once
#include <cstdint>

namespace input {

void Install();

// Raw (pre-injection) DirectInput keyboard state of the last poll, and mouse buttons.
bool RawDown(uint8_t code);
// Newly pressed code since last call to CapturePress (keyboard via GetAsyncKeyState + mouse),
// used by the menu to rebind. Returns 0 if nothing new.
uint8_t CapturePress();

// Menu integration
void SetBlocked(bool blocked);   // block all game input (menu open)
void AddMouseDelta(int dx, int dy);
void AddWheel(int delta);         // WM_MOUSEWHEEL delta: queues WheelUp/WheelDown presses
void TakeMouseDelta(int* dx, int* dy);
void InjectButtons(uint32_t mask, int frames);  // dev: OR these controller bits in for a few frames  // and reset (mouse look)
void PulsePause();                // press Esc for exactly one poll (pause on focus loss)

// Debug/monitor
struct Monitor {
    uint32_t buttons = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0;
    bool walking = false;
    bool padPresent = false;
};
const Monitor& GetMonitor();
bool Walking();
float SpeedLevel();          // speed wheel level 0.2..1
double SpeedChangedAt();     // Now() of the last speed-wheel / zoom change (for the on-screen note)
double ZoomChangedAt();
double Now();
bool Steering();
bool RopeHeld();  // the vine climb modifier is held while Harry is on a vine (this frame)  // mouse-steer key held: the mouse drives the left stick, not the camera

}  // namespace input
