#pragma once

namespace ws {
// Physical display aspect (width / height of the back buffer).
float DisplayAspect();
// Aspect seeded into gameplay cameras (4/3; SetPerspective remaps it).
float CameraAspect();
void SetResolution(unsigned width, unsigned height);
// Degrees added to every gameplay/cutscene camera's vertical FOV (menu, live).
float FovExtra();
// Remap a 4:3-designed camera aspect to the display (identity when widescreen is off).
float MapAspect(float a);
}  // namespace ws
