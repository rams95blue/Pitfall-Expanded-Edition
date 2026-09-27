#include "config.h"

#include <windows.h>

FixConfig g_cfg;

static int ReadInt(const char* ini, const char* sec, const char* key, int def) {
    return static_cast<int>(GetPrivateProfileIntA(sec, key, def, ini));
}

void LoadConfig(const char* ini) {
    FixConfig& c = g_cfg;
    c.width = ReadInt(ini, "Display", "Width", c.width);
    c.height = ReadInt(ini, "Display", "Height", c.height);
    c.windowMode = ReadInt(ini, "Display", "WindowMode", c.windowMode);
    c.refreshRate = ReadInt(ini, "Display", "RefreshRate", c.refreshRate);
    c.msaa = ReadInt(ini, "Graphics", "MSAA", c.msaa);
    c.anisotropy = ReadInt(ini, "Graphics", "Anisotropy", c.anisotropy);
    c.widescreen = ReadInt(ini, "Widescreen", "Enabled", c.widescreen) != 0;
    c.desktopFriendly = ReadInt(ini, "System", "DesktopFriendly", c.desktopFriendly) != 0;
    c.log = ReadInt(ini, "System", "Log", c.log) != 0;
}
