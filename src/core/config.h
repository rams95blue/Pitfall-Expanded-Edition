#pragma once

struct FixConfig {
    // [Display]
    int width = 0;          // 0 = desktop resolution
    int height = 0;
    int windowMode = 0;     // 0 fullscreen, 1 borderless window
    int refreshRate = 60;   // fullscreen refresh; 0 = driver default
    // [Graphics]
    int msaa = 4;           // -1 = game's own "fsaa" setting, 0 off, 2/4/8
    int anisotropy = 16;    // 0/1 off, else max anisotropy
    // [Widescreen]
    bool widescreen = true; // Hor+ aspect correction for the 3D view
    // [System]
    bool desktopFriendly = true;  // no Kbhook, no global hotkeys, don't disable the taskbar
    bool log = true;
};

extern FixConfig g_cfg;

void LoadConfig(const char* iniPath);
