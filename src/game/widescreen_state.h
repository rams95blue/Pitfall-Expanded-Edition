#pragma once

namespace ws {
// Physical display aspect (width / height of the back buffer).
float DisplayAspect();
// Aspect handed to gameplay cameras: DisplayAspect() with widescreen on, else 4/3.
float CameraAspect();
void SetResolution(unsigned width, unsigned height);
}  // namespace ws
