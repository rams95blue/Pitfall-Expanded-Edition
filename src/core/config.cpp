#include "config.h"
#include "testmode.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <windows.h>

#include "../input/bindings.h"
#include "../input/keys.h"
#include "../input/xpad.h"

FixConfig g_cfg;
const char* const kHudRegionKeys[6] = {"TopLeft", "TopRight", "TopCentre", "BottomLeft", "BottomRight", "BottomCentre"};
bool g_gameAttached = false;

namespace {
char g_path[MAX_PATH] = {};

int GetInt(const char* sec, const char* key, int def) {
    return static_cast<int>(GetPrivateProfileIntA(sec, key, def, g_path));
}
bool GetBool(const char* sec, const char* key, bool def) { return GetInt(sec, key, def ? 1 : 0) != 0; }
float GetFloat(const char* sec, const char* key, float def) {
    char buf[64];
    GetPrivateProfileStringA(sec, key, "", buf, sizeof(buf), g_path);
    return buf[0] ? static_cast<float>(atof(buf)) : def;
}
uint32_t GetHex(const char* sec, const char* key, uint32_t def) {
    char buf[32];
    GetPrivateProfileStringA(sec, key, "", buf, sizeof(buf), g_path);
    return buf[0] ? static_cast<uint32_t>(std::strtoul(buf[0] == '#' ? buf + 1 : buf, nullptr, 16)) & 0xFFFFFF : def;
}
uint8_t GetKey(const char* sec, const char* key, uint8_t def) {
    char buf[64];
    GetPrivateProfileStringA(sec, key, "", buf, sizeof(buf), g_path);
    if (!buf[0]) return def;
    return keys::FromName(buf);
}

bool PutStr(const char* sec, const char* key, const char* v) {
    return WritePrivateProfileStringA(sec, key, v, g_path) != 0;
}
bool PutInt(const char* sec, const char* key, int v) {
    char b[32];
    snprintf(b, sizeof(b), "%d", v);
    return PutStr(sec, key, b);
}
bool PutFloat(const char* sec, const char* key, float v) {
    char b[32];
    snprintf(b, sizeof(b), "%.3f", v);
    return PutStr(sec, key, b);
}
}  // namespace

const char* ConfigPath() { return g_path; }

void LoadConfig(const char* ini) {
    strncpy(g_path, ini, MAX_PATH - 1);
    FixConfig& c = g_cfg;
    c.width = GetInt("Display", "Width", c.width);
    c.height = GetInt("Display", "Height", c.height);
    c.windowMode = GetInt("Display", "WindowMode", c.windowMode);
    c.refreshRate = GetInt("Display", "RefreshRate", c.refreshRate);
    c.widescreen = GetBool("Widescreen", "Enabled", c.widescreen);
    c.fovExtra = GetFloat("Display", "FovExtra", c.fovExtra);
    c.cutsceneFov = GetBool("Display", "CutsceneFov", c.cutsceneFov);
    c.cameraFade = GetBool("Display", "CameraFade", c.cameraFade);
    c.showFps = GetBool("Display", "ShowFps", c.showFps);
    c.showTimer = GetBool("Display", "ShowTimer", c.showTimer);
    c.showHarry = GetBool("Display", "ShowHarryInfo", c.showHarry);
    c.showHarry = c.showStatus;  // one switch since 0.50: the panel with Harry's rows, or nothing
    c.showStatus = GetBool("Display", "ShowStatus", c.showStatus);
    c.hud43 = GetBool("Display", "Hud43", c.hud43);
    c.hudCorners = GetBool("Display", "HudCorners", c.hudCorners);
    c.torchLight = GetBool("Graphics", "TorchLight", c.torchLight);
    c.torchStrength = GetFloat("Graphics", "TorchStrength", c.torchStrength);
    c.torchRadius = GetFloat("Graphics", "TorchRadius", c.torchRadius);
    c.torchShadow = GetFloat("Graphics", "TorchShadow", c.torchShadow);
    c.hudScale = GetFloat("HUD", "Scale", c.hudScale);
    for (int r = 0; r < 6; ++r) {
        char buf[64];
        GetPrivateProfileStringA("HUD", kHudRegionKeys[r], "", buf, sizeof(buf), g_path);
        float v[3];
        if (buf[0] && std::sscanf(buf, "%f %f %f", &v[0], &v[1], &v[2]) == 3)
            for (int i = 0; i < 3; ++i) c.hudRegion[r][i] = v[i];
    }
    c.hudAutoHide = GetInt("HUD", "AutoHide", c.hudAutoHide);
    c.hudShowOnHealth = GetBool("HUD", "ShowOnHealth", c.hudShowOnHealth);
    c.hudHideDelay = GetFloat("HUD", "HideDelay", c.hudHideDelay);
    c.hudNotes = GetBool("HUD", "Notes", c.hudNotes);
    c.pictureShape = GetInt("Display", "PictureShape", c.pictureShape);
    c.tipsHud = GetBool("HUD", "TipsInHud", c.tipsHud);
    c.tipSeconds = GetFloat("HUD", "TipSeconds", c.tipSeconds);
    c.gameTipSeconds = GetFloat("HUD", "GameTipSeconds", c.gameTipSeconds);
    c.speedNoteSeconds = GetFloat("HUD", "SpeedNoteSeconds", c.speedNoteSeconds);
    c.cameraNoteSeconds = GetFloat("HUD", "CameraNoteSeconds", c.cameraNoteSeconds);
    c.mapNoteSeconds = GetFloat("HUD", "MapNoteSeconds", c.mapNoteSeconds);
    c.tipScale = GetFloat("HUD", "TipScale", c.tipScale);
    c.tipColor = GetHex("HUD", "TipColor", c.tipColor);
    c.tipOutline = GetHex("HUD", "TipOutline", c.tipOutline);
    c.zoneScale = GetFloat("HUD", "ZoneScale", c.zoneScale);
    c.zoneColor = GetHex("HUD", "ZoneColor", c.zoneColor);
    c.zoneSeconds = GetFloat("HUD", "ZoneSeconds", c.zoneSeconds);
    c.exitColor = GetHex("HUD", "ExitColor", c.exitColor);
    c.tipPlace = GetInt("HUD", "TipPlace", c.tipPlace);
    c.tipCenterScale = GetFloat("HUD", "TipCenterScale", c.tipCenterScale);
    c.tipCenterColor = GetHex("HUD", "TipCenterColor", c.tipCenterColor);
    c.tipCenterEdge = GetHex("HUD", "TipCenterEdge", c.tipCenterEdge);
    c.zoneEdge = GetHex("HUD", "ZoneEdge", c.zoneEdge);
    c.exitScale = GetFloat("HUD", "ExitScale", c.exitScale);
    c.exitEdge = GetHex("HUD", "ExitEdge", c.exitEdge);
    c.exitSeconds = GetFloat("HUD", "ExitSeconds", c.exitSeconds);
    c.captionScale = GetFloat("HUD", "CaptionScale", c.captionScale);
    c.captionColor = GetHex("HUD", "CaptionColor", c.captionColor);
    c.captionEdge = GetHex("HUD", "CaptionEdge", c.captionEdge);
    c.captionSeconds = GetFloat("HUD", "CaptionSeconds", c.captionSeconds);
    c.bottomMargin = GetFloat("HUD", "BottomTextAt", c.bottomMargin);
    c.bottomGap = GetFloat("HUD", "BottomTextGap", c.bottomGap);
    c.bottomWidth = GetFloat("HUD", "BottomTextWidth", c.bottomWidth);
    c.bottomFont = GetInt("HUD", "BottomTextFont", c.bottomFont);
    c.bottomEdge = GetFloat("HUD", "BottomTextEdge", c.bottomEdge);
    c.bottomBackdrop = GetFloat("HUD", "BottomTextBackdrop", c.bottomBackdrop);
    c.tipIcons = GetBool("HUD", "TipIcons", c.tipIcons);
    c.tipReadSpeed = GetFloat("HUD", "TipReadSpeed", c.tipReadSpeed);
    c.iconScale = GetFloat("HUD", "IconScale", c.iconScale);
    c.pickupJingle = GetBool("HUD", "PickupJingle", c.pickupJingle);
    c.receivedBox = GetBool("HUD", "ReceivedBox", c.receivedBox);
    c.fpsLimit = GetInt("Display", "FpsLimit", c.fpsLimit);
    c.renderer = GetInt("Display", "Renderer", c.renderer);
    c.drawDistance = GetFloat("Display", "DrawDistance", c.drawDistance);
    c.farLayerDepth = GetBool("Display", "FarLayerDepth", c.farLayerDepth);
    c.objectDistance = GetFloat("Display", "ObjectDistance", c.objectDistance);
    c.vsync = GetBool("Display", "VSync", c.vsync);
    c.vsyncCompositor = GetBool("Display", "WindowedVSync", c.vsyncCompositor);

    c.msaa = GetInt("Graphics", "MSAA", c.msaa);
    c.anisotropy = GetInt("Graphics", "Anisotropy", c.anisotropy);
    c.shadowResolution = GetInt("Graphics", "ShadowResolution", c.shadowResolution);
    c.pauseBackdrop = GetInt("Display", "PauseBackdrop", c.pauseBackdrop);
    c.ao = GetBool("Graphics", "AmbientOcclusion", c.ao);
    c.aoStrength = GetFloat("Graphics", "AOStrength", c.aoStrength);
    c.aoRadius = GetFloat("Graphics", "AORadius", c.aoRadius);
    c.fxaa = GetInt("Graphics", "FXAA", c.fxaa);
    c.aaType = GetInt("Graphics", "PostAAType", c.aaType);
    c.bloom = GetBool("Graphics", "Bloom", c.bloom);
    c.colorGrading = GetBool("Graphics", "ColorGrading", c.colorGrading);
    c.sunShafts = GetBool("Graphics", "SunShafts", c.sunShafts);
    c.sharpen = GetBool("Graphics", "Sharpen", c.sharpen);
    c.sharpenStrength = GetFloat("Graphics", "SharpenStrength", c.sharpenStrength);
    c.dof = GetBool("Graphics", "DepthOfField", c.dof);
    c.rtDepthFix = GetBool("Graphics", "RenderTargetDepthFix", c.rtDepthFix);
    c.waterReflectionSize = GetInt("Graphics", "WaterReflectionSize", c.waterReflectionSize);
    c.waterTextureSize = GetInt("Graphics", "WaterTextureSize", c.waterTextureSize);
    c.waterLayerMix = GetInt("Graphics", "WaterLayerMix", c.waterLayerMix);
    c.underwaterLook = GetBool("Graphics", "UnderwaterLook", c.underwaterLook);
    c.waterLimbs = GetBool("Graphics", "WaterLimbs", c.waterLimbs);
    c.waterWaveStrength = GetFloat("Graphics", "WaterWaveStrength", c.waterWaveStrength);
    c.waterShowUnder = GetBool("Graphics", "WaterShowUnder", c.waterShowUnder);
    c.waterShore = GetBool("Graphics", "WaterShore", c.waterShore);
    c.waterShoreWidth = GetFloat("Graphics", "WaterShoreWidth", c.waterShoreWidth);
    c.waterShoreFoam = GetFloat("Graphics", "WaterShoreFoam", c.waterShoreFoam);
    c.mudShore = GetBool("Graphics", "MudShore", c.mudShore);
    c.mudShoreWidth = GetFloat("Graphics", "MudShoreWidth", c.mudShoreWidth);
    c.mudShoreDark = GetFloat("Graphics", "MudShoreDark", c.mudShoreDark);
    c.wetHarry = GetBool("Graphics", "WetHarry", c.wetHarry);
    c.wetDryTime = GetFloat("Graphics", "WetDryTime", c.wetDryTime);
    c.wetDropStyle = GetInt("Graphics", "WetDropStyle", c.wetDropStyle);
    c.wetTorchDryTime = GetFloat("Graphics", "WetTorchDryTime", c.wetTorchDryTime);
    c.wetSkin = GetFloat("Graphics", "WetSkin", c.wetSkin);
    c.iceBlockLit = GetBool("Graphics", "IceBlockLighting", c.iceBlockLit);
    c.waterReflections = GetInt("Graphics", "WaterReflections", -1);
    if (c.waterReflections < 0) {  // an ini from before 0.60: both old switches off = every frame, else balanced
        const bool cull = GetBool("Graphics", "WaterReflectionCull", true), share = GetBool("Graphics", "WaterReflectionShare", true);
        c.waterReflections = !cull && !share ? 0 : 1;
    }
    if (c.waterReflections > 2) c.waterReflections = 2;
    c.waterClarity = GetFloat("Graphics", "WaterClarity", c.waterClarity);
    c.aoDepthCopy = GetInt("Graphics", "AODepthCopy", c.aoDepthCopy);
    c.aoWithMsaa = GetInt("Graphics", "AOWithMSAA", c.aoWithMsaa);
    c.dxvkResolveZ = GetBool("Graphics", "DxvkResolveZ", c.dxvkResolveZ);
    c.dxvkDescriptorHeap = GetBool("Graphics", "DxvkDescriptorHeap", c.dxvkDescriptorHeap);
    c.aoDistance = GetFloat("Graphics", "AODistance", c.aoDistance);
    c.aoQuality = GetInt("Graphics", "AOQuality", c.aoQuality);
    if (c.aoQuality < 0 || c.aoQuality > 2) c.aoQuality = 1;
    if (c.fxaa < 0 || c.fxaa > 2) c.fxaa = 1;
    if (c.aaType < 0 || c.aaType > 1) c.aaType = 0;
    if (!(c.sharpenStrength >= 0.0f && c.sharpenStrength <= 1.0f)) c.sharpenStrength = 0.5f;
    c.aoDebugView = GetBool("Debug", "AOView", c.aoDebugView);

    c.shadows = GetInt("Game", "DetailedShadows", c.shadows);
    c.hiResWater = GetInt("Game", "HiResWater", c.hiResWater);
    c.waterFix = GetBool("Graphics", "WaterFix", c.waterFix);
    c.waterShader = GetBool("Graphics", "WaterShader", c.waterShader);
    c.waterGlint = GetFloat("Graphics", "WaterGlint", c.waterGlint);
    c.waterDetail = GetInt("Graphics", "WaterDetail", c.waterDetail);
    c.waterSplash = GetFloat("Graphics", "WaterSplash", c.waterSplash);
    c.fog = GetInt("Game", "Fog", c.fog);
    c.particles = GetInt("Game", "Particles", c.particles);
    c.hqModels = GetInt("Game", "HighQualityModels", c.hqModels);
    c.distClip = GetInt("Game", "DistanceClipping", c.distClip);
    c.distance = GetInt("Game", "Distance", c.distance);

    c.overrideBindings = GetBool("Controls", "OverrideBindings", c.overrideBindings);
    c.menuKey = GetKey("Controls", "MenuKey", c.menuKey);
    c.walkKey = GetKey("Controls", "WalkKey", c.walkKey);
    c.speedWheel = GetBool("Controls", "SpeedControl", GetBool("Controls", "SpeedWheel", c.speedWheel));  // 0.12: SpeedWheel
    c.speedWheelStep = GetFloat("Controls", "SpeedWheelStep", c.speedWheelStep);
    if (!(c.speedWheelStep >= 0.02f && c.speedWheelStep <= 0.5f)) c.speedWheelStep = 0.1f;
    c.zoomInKey = GetKey("Controls", "ZoomInKey", c.zoomInKey);
    c.zoomOutKey = GetKey("Controls", "ZoomOutKey", c.zoomOutKey);
    c.breakdanceKey = GetKey("Controls", "BreakdanceKey", c.breakdanceKey);
    c.heroicDiveKey = GetKey("Controls", "HeroicDiveKey", c.heroicDiveKey);
    c.noclipImmortal = GetBool("Dev", "NoclipImmortal", c.noclipImmortal);
    c.noclipHidden = GetBool("Dev", "NoclipHidden", c.noclipHidden);
    c.risingKickKey = GetKey("Controls", "RisingKickKey", c.risingKickKey);
    c.speedUpKey = GetKey("Controls", "SpeedUpKey", c.speedUpKey);
    c.speedDownKey = GetKey("Controls", "SpeedDownKey", c.speedDownKey);
    c.zoomStep = GetFloat("Controls", "ZoomStep", c.zoomStep);
    if (!(c.zoomStep >= 0.0f && c.zoomStep <= 1.0f)) c.zoomStep = 0.0f;
    c.cameraDistance = GetFloat("Controls", "CameraDistance", c.cameraDistance);
    c.grabSteer = GetBool("Controls", "MouseSteer", c.grabSteer);
    c.steerCamera = GetBool("Controls", "SteerCamera", c.steerCamera);
    c.steerKey = GetKey("Controls", "MouseSteerKey", c.steerKey);
    c.skipCutsceneKey = GetKey("Controls", "SkipCutsceneKey", c.skipCutsceneKey);
    c.screenshotKey = GetKey("Controls", "ScreenshotKey", c.screenshotKey);
    c.hideHudKey = GetKey("Controls", "HideHudKey", c.hideHudKey);
    c.steerTarget = GetInt("Controls", "MouseSteerTarget", c.steerTarget);
    c.walkMode = GetInt("Controls", "WalkMode", c.walkMode);
    c.escBack = GetBool("Controls", "EscBack", c.escBack);
    c.swimInvert = GetBool("Controls", "SwimInvert", c.swimInvert);
    c.walkSpeed = GetFloat("Controls", "WalkSpeed", c.walkSpeed);
    c.quickItems = GetBool("Controls", "QuickItems", c.quickItems);
    for (int i = 0; i < 4; ++i) {
        char k[16];
        snprintf(k, sizeof(k), "QuickItem%d", i + 1);
        c.quickItemKeys[i] = GetKey("Controls", k, c.quickItemKeys[i]);
    }
    c.itemWheelKeys = GetBool("Controls", "ItemWheelKeys", c.itemWheelKeys);
    {
        static const char* kDir[4] = {"ItemWheelUp", "ItemWheelDown", "ItemWheelLeft", "ItemWheelRight"};
        for (int i = 0; i < 4; ++i) c.itemWheelKey[i] = GetKey("Controls", kDir[i], c.itemWheelKey[i]);
    }
    c.itemMouse = GetBool("Controls", "ItemMouse", c.itemMouse);
    c.itemMouseKey = GetKey("Controls", "ItemMouseKey", c.itemMouseKey);
    {
        char b[64];
        GetPrivateProfileStringA("Controls", "ItemMouseButtons", "", b, sizeof(b), g_path);
        int v[5];
        if (sscanf(b, "%d,%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3], &v[4]) == 5)
            for (int i = 0; i < 5; ++i) c.itemMouseDir[i] = v[i] >= 0 && v[i] <= 5 ? v[i] : 0;
    }
    c.mouseCamera = GetBool("Controls", "MouseLook", c.mouseCamera);  // 0.2 "MouseCamera" (right stick) is gone
    c.mouseSens = GetFloat("Controls", "MouseSensitivity", c.mouseSens);
    c.mouseInvertX = GetBool("Controls", "MouseInvertX", c.mouseInvertX);
    c.mouseHold = GetFloat("Controls", "CameraHold", c.mouseHold);
    c.cameraFreePitch = GetBool("Controls", "CameraFreePitch", c.cameraFreePitch);
    c.cameraLookUp = GetBool("Controls", "CameraLookUp", c.cameraLookUp);
    c.mouseInLook = GetBool("Controls", "MouseInLookMode", c.mouseInLook);
    c.mouseInvertY = GetBool("Controls", "MouseInvertY", c.mouseInvertY);
    c.mouseSensY = GetFloat("Controls", "MouseSensY", c.mouseSensY);
    c.slingMouse = GetBool("Controls", "SlingMouse", c.slingMouse);
    c.slingSens = GetFloat("Controls", "SlingSens", c.slingSens);
    c.slingWalk = GetBool("Controls", "SlingWalk", c.slingWalk);
    c.slingWalkSpeed = GetFloat("Controls", "SlingWalkSpeed", c.slingWalkSpeed);
    c.slingWalkLegs = GetBool("Controls", "SlingWalkLegs", c.slingWalkLegs);
    c.xinput = GetBool("Gamepad", "XInput", c.xinput);
    c.padDeadzone = GetFloat("Gamepad", "Deadzone", c.padDeadzone);
    c.padCameraSpeed = GetFloat("Gamepad", "CameraSpeed", c.padCameraSpeed);
    c.padInvertX = GetBool("Gamepad", "InvertX", c.padInvertX);
    c.padInvertY = GetBool("Gamepad", "InvertY", c.padInvertY);
    xpad::DefaultMap();
    for (int b = 0; b < xpad::kButtons; ++b) {
        char buf[32];
        GetPrivateProfileStringA("Gamepad", xpad::ButtonName(b), "", buf, sizeof(buf), g_path);
        const int a = buf[0] ? xpad::ActionFromName(buf) : -1;
        if (a >= 0) xpad::g_map[b] = a;
    }

    c.desktopFriendly = GetBool("System", "DesktopFriendly", c.desktopFriendly);
    c.backgroundAudio = GetBool("System", "BackgroundAudio", c.backgroundAudio);
    c.masterVolume = GetInt("Audio", "MasterVolume", c.masterVolume);
    if (c.masterVolume < 0 || c.masterVolume > 100) c.masterVolume = 100;
    c.audioMixer = GetBool("Audio", "Mixer", c.audioMixer);
    c.reverb = GetBool("Audio", "Reverb", c.reverb);
    c.reverbOpen = GetBool("Audio", "ReverbOpenSky", c.reverbOpen);
    c.reverbLevel = GetFloat("Audio", "ReverbLevel", c.reverbLevel);
    if (!(c.reverbLevel >= 0 && c.reverbLevel <= 2)) c.reverbLevel = 1.0f;
    c.stereoPan = GetBool("Audio", "StereoPan", c.stereoPan);
    c.underwaterFilter = GetBool("Audio", "Underwater", c.underwaterFilter);
    c.underwaterMusic = GetBool("Audio", "UnderwaterMusic", c.underwaterMusic);
    c.engineHeapMB = GetInt("System", "EngineHeapMB", c.engineHeapMB);
    if (c.engineHeapMB < 92 || c.engineHeapMB > 1024) c.engineHeapMB = 192;
    c.hiresSounds = GetBool("Audio", "HiResSounds", c.hiresSounds);
    c.soundCacheMB = GetInt("Audio", "SoundCacheMB", c.soundCacheMB);
    if (c.soundCacheMB < 16 || c.soundCacheMB > 1024) c.soundCacheMB = 160;
    c.altF4Quits = GetBool("System", "AltF4Quits", c.altF4Quits);
    c.pauseOnFocusLoss = GetBool("System", "PauseOnFocusLoss", c.pauseOnFocusLoss);
    c.skipIntros = GetBool("System", "SkipIntroMovies", c.skipIntros);
    c.skipToBook = GetBool("System", "SkipToBook", c.skipToBook);
    c.menuTheme = GetInt("System", "MenuStyle", c.menuTheme);
    c.mods = GetBool("System", "Mods", c.mods);
    {
        char packs[sizeof(c.modPacks)];
        GetPrivateProfileStringA("Mods", "Packs", c.modPacks, packs, sizeof(packs), g_path);
        std::memcpy(c.modPacks, packs, sizeof(packs));
        char into[sizeof(c.importInto)];
        GetPrivateProfileStringA("Mods", "ImportInto", c.importInto, into, sizeof(into), g_path);
        std::memcpy(c.importInto, into, sizeof(into));
    }
    c.texCache = GetBool("Textures", "Cache", c.texCache);
    c.tempMapEdits = GetBool("System", "TemporaryMapEdits", c.tempMapEdits);
    c.devFeatures = GetBool("System", "DebugFeatures", c.devFeatures);
    c.branding = GetBool("System", "Branding", c.branding);
    c.titleScreen = GetInt("System", "TitleScreen", c.titleScreen);
    c.splash = GetInt("System", "Splash", c.splash);
    c.plugins = GetBool("System", "Plugins", c.plugins);
    c.bookMenu = GetBool("System", "BookMenu", c.bookMenu);
    c.skipLoadMessage = GetBool("System", "SkipLoadMessage", c.skipLoadMessage);
    c.skipCutscenes = GetInt("System", "SkipCutscenes", c.skipCutscenes);
    if (c.skipCutscenes < 0 || c.skipCutscenes > 2) c.skipCutscenes = 0;
    c.jiggle = GetBool("Jiggle", "Enabled", c.jiggle);
    c.jiggleStrength = GetFloat("Jiggle", "Strength", c.jiggleStrength);
    c.headLook = GetBool("Jiggle", "HeadLook", c.headLook);
    c.headLookStrength = GetFloat("Jiggle", "HeadLookStrength", c.headLookStrength);
    c.jiggleStiffness = GetFloat("Jiggle", "Stiffness", c.jiggleStiffness);
    c.jiggleDamping = GetFloat("Jiggle", "Damping", c.jiggleDamping);
    c.chestJiggle = GetBool("Jiggle", "Chest", c.chestJiggle);
    c.gluteJiggle = GetBool("Jiggle", "Glutes", c.gluteJiggle);
    c.thighJiggle = GetBool("Jiggle", "Thighs", c.thighJiggle);
    c.bellyJiggle = GetBool("Jiggle", "Belly", c.bellyJiggle);
    c.bhop = GetBool("Movement", "Momentum", c.bhop);
    c.bhopAirStrafe = GetBool("Movement", "AirStrafe", c.bhopAirStrafe);
    c.bhopAirControl = GetBool("Movement", "AirControl", c.bhopAirControl);
    c.bhopAirAccel = GetFloat("Movement", "AirAccelerate", c.bhopAirAccel);
    c.bhopAirCap = GetFloat("Movement", "AirStrafeCap", c.bhopAirCap);
    c.bhopMaxSpeed = GetFloat("Movement", "MaxSpeed", c.bhopMaxSpeed);
    c.bhopAutoHop = GetBool("Movement", "HoldToHop", c.bhopAutoHop);
    c.bhopGroundModel = GetBool("Movement", "QuakeGround", c.bhopGroundModel);
    c.bhopFriction = GetFloat("Movement", "GroundFriction", c.bhopFriction);
    c.bhopGroundAccel = GetFloat("Movement", "GroundAccelerate", c.bhopGroundAccel);
    c.bhopStopSpeed = GetFloat("Movement", "StopSpeed", c.bhopStopSpeed);
    c.glideSpeed = GetFloat("Movement", "GlideSpeed", c.glideSpeed);
    c.glideFriction = GetFloat("Movement", "GlideFriction", c.glideFriction);
    c.bhopAirModel = GetInt("Movement", "AirModel", c.bhopAirModel);
    c.bhopQAirAccel = GetFloat("Movement", "QuakeAirAccelerate", c.bhopQAirAccel);
    c.bhopQAirStop = GetFloat("Movement", "QuakeAirStopAccelerate", c.bhopQAirStop);
    c.bhopQStrafeAccel = GetFloat("Movement", "QuakeStrafeAccelerate", c.bhopQStrafeAccel);
    c.bhopQAirControl = GetFloat("Movement", "QuakeAirControl", c.bhopQAirControl);
    c.bhopDoubleRedirect = GetBool("Movement", "DoubleJumpRedirect", c.bhopDoubleRedirect);
    c.bhopJumpBuffer = GetFloat("Movement", "JumpBuffer", c.bhopJumpBuffer);
    c.bhopSpeedJump = GetFloat("Movement", "SpeedJump", c.bhopSpeedJump);
    c.bhopRollMomentum = GetBool("Movement", "RollMomentum", c.bhopRollMomentum);
    c.bhopWindow = GetFloat("Movement", "HopWindow", c.bhopWindow);
    c.bhopHopBoost = GetFloat("Movement", "HopBoost", c.bhopHopBoost);
    c.bhopHopBoostMode = GetInt("Movement", "HopBoostMode", c.bhopHopBoostMode);
    c.bhopInstantHop = GetBool("Movement", "InstantHop", c.bhopInstantHop);
    c.heroicHold = GetFloat("Movement", "HeroicHold", c.heroicHold);
    c.bhopAirTurn = GetFloat("Movement", "AirTurn", c.bhopAirTurn);
    c.bhopLateWindow = GetFloat("Movement", "HopPressWindow", c.bhopLateWindow);
    c.bhopDoubleBoost = GetFloat("Movement", "DoubleJumpComboBoost", c.bhopDoubleBoost);
    c.bhopRollJump = GetBool("Movement", "RollJump", c.bhopRollJump);
    c.bhopRollJumpBoost = GetFloat("Movement", "RollJumpBoost", c.bhopRollJumpBoost);
    c.bhopRollBoost = GetFloat("Movement", "RollJumpComboBoost", c.bhopRollBoost);
    c.bhopAirDash = GetBool("Movement", "AirDash", c.bhopAirDash);
    c.vineClimb = GetBool("Movement", "VineClimb", c.vineClimb);
    c.tutorials = GetBool("Gameplay", "Tutorials", c.tutorials);
    c.vineClimbButton = GetInt("Movement", "VineClimbButton", c.vineClimbButton);
    c.ropeKeys = GetBool("Movement", "RopeKeys", c.ropeKeys);
    c.ropeUpKey = GetKey("Controls", "RopeUpKey", c.ropeUpKey);
    c.ropeDownKey = GetKey("Controls", "RopeDownKey", c.ropeDownKey);
    c.ropeModKey = GetKey("Controls", "RopeModKey", c.ropeModKey);
    c.waterMomentum = GetBool("Movement", "WaterMomentum", c.waterMomentum);
    c.waterGlide = GetFloat("Movement", "WaterGlide", c.waterGlide);
    c.bhopAirDashBoost = GetFloat("Movement", "AirDashBoost", c.bhopAirDashBoost);
    c.chestStrength = GetFloat("Jiggle", "ChestStrength", c.chestStrength);
    c.gluteStrength = GetFloat("Jiggle", "GluteStrength", c.gluteStrength);
    c.thighStrength = GetFloat("Jiggle", "ThighStrength", c.thighStrength);
    c.bellyStrength = GetFloat("Jiggle", "BellyStrength", c.bellyStrength);
    c.texDump = GetBool("Textures", "Dump", c.texDump);
    c.texCompress = GetBool("Textures", "Compress", c.texCompress);
    c.log = GetBool("System", "Log", c.log);

    c.debugOpenMenu = GetBool("Debug", "OpenMenu", c.debugOpenMenu);
    c.debugDumpEvery = GetInt("Debug", "DumpEvery", c.debugDumpEvery);
    c.debugDumpMax = GetInt("Debug", "DumpMax", c.debugDumpMax);
    c.debugDumpStart = GetInt("Debug", "DumpStart", c.debugDumpStart);
    c.debugInputLog = GetBool("Debug", "InputLog", c.debugInputLog);
    c.debugTrace = GetBool("Debug", "Trace", c.debugTrace);
    c.verbose = GetBool("Debug", "Verbose", c.verbose);
    c.debugLoadProfile = GetBool("Debug", "LoadProfile", c.debugLoadProfile);
    c.texBackground = GetBool("Textures", "Background", c.texBackground);
    c.debugDumpKey = GetBool("Debug", "DumpKey", c.debugDumpKey);

    bindings::Load(g_path);
    testmode::AfterLoad();
}

bool SaveConfig() {
    FixConfig user = g_cfg;
    testmode::UserValues(user);  // test mode's values are never saved: the player's are
    const FixConfig& c = user;
    bool ok = true;
    ok &= PutInt("Display", "Width", c.width);
    ok &= PutInt("Display", "Height", c.height);
    ok &= PutInt("Display", "WindowMode", c.windowMode);
    ok &= PutInt("Display", "RefreshRate", c.refreshRate);
    ok &= PutFloat("Display", "FovExtra", c.fovExtra);
    ok &= PutInt("Display", "CutsceneFov", c.cutsceneFov);
    ok &= PutInt("Display", "CameraFade", c.cameraFade);
    ok &= PutInt("Display", "ShowFps", c.showFps);
    ok &= PutInt("Display", "ShowTimer", c.showTimer);
    ok &= PutInt("Display", "ShowHarryInfo", c.showHarry);
    ok &= PutInt("Display", "ShowStatus", c.showStatus);
    ok &= PutInt("Display", "Hud43", c.hud43);
    ok &= PutInt("Display", "HudCorners", c.hudCorners);
    ok &= PutInt("Graphics", "TorchLight", c.torchLight);
    ok &= PutFloat("Graphics", "TorchStrength", c.torchStrength);
    ok &= PutFloat("Graphics", "TorchRadius", c.torchRadius);
    ok &= PutFloat("Graphics", "TorchShadow", c.torchShadow);
    ok &= PutFloat("HUD", "Scale", c.hudScale);
    for (int r = 0; r < 6; ++r) {
        char b[64];
        snprintf(b, sizeof(b), "%.2f %.1f %.1f", c.hudRegion[r][0], c.hudRegion[r][1], c.hudRegion[r][2]);
        ok &= PutStr("HUD", kHudRegionKeys[r], b);
    }
    ok &= PutInt("HUD", "AutoHide", c.hudAutoHide);
    ok &= PutInt("HUD", "ShowOnHealth", c.hudShowOnHealth);
    ok &= PutFloat("HUD", "HideDelay", c.hudHideDelay);
    ok &= PutInt("HUD", "Notes", c.hudNotes);
    ok &= PutInt("Display", "PictureShape", c.pictureShape);
    ok &= PutInt("HUD", "TipsInHud", c.tipsHud);
    ok &= PutFloat("HUD", "TipSeconds", c.tipSeconds);
    ok &= PutFloat("HUD", "GameTipSeconds", c.gameTipSeconds);
    ok &= PutFloat("HUD", "SpeedNoteSeconds", c.speedNoteSeconds);
    ok &= PutFloat("HUD", "CameraNoteSeconds", c.cameraNoteSeconds);
    ok &= PutFloat("HUD", "MapNoteSeconds", c.mapNoteSeconds);
    {
        char b[16];
        ok &= PutFloat("HUD", "TipScale", c.tipScale);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.tipColor & 0xFFFFFF)), ok &= PutStr("HUD", "TipColor", b);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.tipOutline & 0xFFFFFF)), ok &= PutStr("HUD", "TipOutline", b);
        ok &= PutFloat("HUD", "ZoneScale", c.zoneScale);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.zoneColor & 0xFFFFFF)), ok &= PutStr("HUD", "ZoneColor", b);
        ok &= PutFloat("HUD", "ZoneSeconds", c.zoneSeconds);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.exitColor & 0xFFFFFF)), ok &= PutStr("HUD", "ExitColor", b);
        ok &= PutInt("HUD", "TipPlace", c.tipPlace);
        ok &= PutFloat("HUD", "TipCenterScale", c.tipCenterScale);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.tipCenterColor & 0xFFFFFF)), ok &= PutStr("HUD", "TipCenterColor", b);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.tipCenterEdge & 0xFFFFFF)), ok &= PutStr("HUD", "TipCenterEdge", b);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.zoneEdge & 0xFFFFFF)), ok &= PutStr("HUD", "ZoneEdge", b);
        ok &= PutFloat("HUD", "ExitScale", c.exitScale);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.exitEdge & 0xFFFFFF)), ok &= PutStr("HUD", "ExitEdge", b);
        ok &= PutFloat("HUD", "ExitSeconds", c.exitSeconds);
        ok &= PutFloat("HUD", "CaptionScale", c.captionScale);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.captionColor & 0xFFFFFF)), ok &= PutStr("HUD", "CaptionColor", b);
        std::snprintf(b, sizeof(b), "%06X", static_cast<unsigned>(c.captionEdge & 0xFFFFFF)), ok &= PutStr("HUD", "CaptionEdge", b);
        ok &= PutFloat("HUD", "CaptionSeconds", c.captionSeconds);
        ok &= PutFloat("HUD", "BottomTextAt", c.bottomMargin);
        ok &= PutFloat("HUD", "BottomTextGap", c.bottomGap);
        ok &= PutFloat("HUD", "BottomTextWidth", c.bottomWidth);
        ok &= PutInt("HUD", "BottomTextFont", c.bottomFont);
        ok &= PutFloat("HUD", "BottomTextEdge", c.bottomEdge);
        ok &= PutFloat("HUD", "BottomTextBackdrop", c.bottomBackdrop);
        ok &= PutInt("HUD", "TipIcons", c.tipIcons);
        ok &= PutFloat("HUD", "TipReadSpeed", c.tipReadSpeed);
        ok &= PutFloat("HUD", "IconScale", c.iconScale);
        ok &= PutInt("HUD", "PickupJingle", c.pickupJingle);
        ok &= PutInt("HUD", "ReceivedBox", c.receivedBox);
    }
    ok &= PutInt("Display", "FpsLimit", c.fpsLimit);
    ok &= PutInt("Display", "Renderer", c.renderer);
    ok &= PutFloat("Display", "DrawDistance", c.drawDistance);
    ok &= PutInt("Display", "FarLayerDepth", c.farLayerDepth);
    ok &= PutFloat("Display", "ObjectDistance", c.objectDistance);
    ok &= PutInt("Display", "VSync", c.vsync);
    ok &= PutInt("Display", "WindowedVSync", c.vsyncCompositor);
    ok &= PutInt("Widescreen", "Enabled", c.widescreen);

    ok &= PutInt("Graphics", "MSAA", c.msaa);
    ok &= PutInt("Graphics", "Anisotropy", c.anisotropy);
    ok &= PutInt("Graphics", "ShadowResolution", c.shadowResolution);
    ok &= PutInt("Display", "PauseBackdrop", c.pauseBackdrop);
    ok &= PutInt("Graphics", "AmbientOcclusion", c.ao);
    ok &= PutFloat("Graphics", "AOStrength", c.aoStrength);
    ok &= PutFloat("Graphics", "AORadius", c.aoRadius);
    ok &= PutInt("Graphics", "FXAA", c.fxaa);
    ok &= PutInt("Graphics", "PostAAType", c.aaType);
    ok &= PutInt("Graphics", "Bloom", c.bloom);
    ok &= PutInt("Graphics", "ColorGrading", c.colorGrading);
    ok &= PutInt("Graphics", "SunShafts", c.sunShafts);
    ok &= PutInt("Graphics", "Sharpen", c.sharpen);
    ok &= PutFloat("Graphics", "SharpenStrength", c.sharpenStrength);
    ok &= PutInt("Debug", "Trace", c.debugTrace);
    ok &= PutInt("Debug", "Verbose", c.verbose);
    ok &= PutInt("Debug", "LoadProfile", c.debugLoadProfile);
    ok &= PutInt("Textures", "Background", c.texBackground);
    ok &= PutInt("Graphics", "DepthOfField", c.dof);
    ok &= PutInt("Graphics", "RenderTargetDepthFix", c.rtDepthFix);
    ok &= PutInt("Graphics", "WaterReflectionSize", c.waterReflectionSize);
    ok &= PutInt("Graphics", "WaterTextureSize", c.waterTextureSize);
    ok &= PutInt("Graphics", "WaterLayerMix", c.waterLayerMix);
    ok &= PutInt("Graphics", "UnderwaterLook", c.underwaterLook);
    ok &= PutInt("Graphics", "WaterLimbs", c.waterLimbs);
    ok &= PutFloat("Graphics", "WaterWaveStrength", c.waterWaveStrength);
    ok &= PutInt("Graphics", "WaterShowUnder", c.waterShowUnder);
    ok &= PutInt("Graphics", "WaterShore", c.waterShore);
    ok &= PutFloat("Graphics", "WaterShoreWidth", c.waterShoreWidth);
    ok &= PutFloat("Graphics", "WaterShoreFoam", c.waterShoreFoam);
    ok &= PutInt("Graphics", "MudShore", c.mudShore);
    ok &= PutFloat("Graphics", "MudShoreWidth", c.mudShoreWidth);
    ok &= PutFloat("Graphics", "MudShoreDark", c.mudShoreDark);
    ok &= PutInt("Graphics", "WetHarry", c.wetHarry);
    ok &= PutFloat("Graphics", "WetDryTime", c.wetDryTime);
    ok &= PutInt("Graphics", "WetDropStyle", c.wetDropStyle);
    ok &= PutFloat("Graphics", "WetTorchDryTime", c.wetTorchDryTime);
    ok &= PutFloat("Graphics", "WetSkin", c.wetSkin);
    ok &= PutInt("Graphics", "IceBlockLighting", c.iceBlockLit);
    ok &= PutInt("Graphics", "WaterReflections", c.waterReflections);
    ok &= PutFloat("Graphics", "WaterClarity", c.waterClarity);
    ok &= PutInt("Graphics", "AODepthCopy", c.aoDepthCopy);
    ok &= PutInt("Graphics", "AOWithMSAA", c.aoWithMsaa);
    ok &= PutInt("Graphics", "DxvkResolveZ", c.dxvkResolveZ);
    ok &= PutInt("Graphics", "DxvkDescriptorHeap", c.dxvkDescriptorHeap);
    ok &= PutFloat("Graphics", "AODistance", c.aoDistance);
    ok &= PutInt("Graphics", "AOQuality", c.aoQuality);

    ok &= PutInt("Game", "DetailedShadows", c.shadows);
    ok &= PutInt("Game", "HiResWater", c.hiResWater);
    ok &= PutInt("Graphics", "WaterFix", c.waterFix);
    ok &= PutInt("Graphics", "WaterShader", c.waterShader);
    ok &= PutFloat("Graphics", "WaterGlint", c.waterGlint);
    ok &= PutInt("Graphics", "WaterDetail", c.waterDetail);
    ok &= PutFloat("Graphics", "WaterSplash", c.waterSplash);
    ok &= PutInt("Game", "Fog", c.fog);
    ok &= PutInt("Game", "Particles", c.particles);
    ok &= PutInt("Game", "HighQualityModels", c.hqModels);
    ok &= PutInt("Game", "DistanceClipping", c.distClip);
    ok &= PutInt("Game", "Distance", c.distance);

    ok &= PutInt("Controls", "OverrideBindings", c.overrideBindings);
    ok &= PutStr("Controls", "MenuKey", keys::Name(c.menuKey));
    ok &= PutStr("Controls", "WalkKey", keys::Name(c.walkKey));
    ok &= PutInt("Controls", "SpeedControl", c.speedWheel);
    ok &= PutFloat("Controls", "SpeedWheelStep", c.speedWheelStep);
    ok &= PutStr("Controls", "SpeedUpKey", keys::Name(c.speedUpKey));
    ok &= PutStr("Controls", "SpeedDownKey", keys::Name(c.speedDownKey));
    ok &= PutFloat("Controls", "ZoomStep", c.zoomStep);
    ok &= PutStr("Controls", "ZoomInKey", keys::Name(c.zoomInKey));
    ok &= PutStr("Controls", "ZoomOutKey", keys::Name(c.zoomOutKey));
    ok &= PutStr("Controls", "BreakdanceKey", keys::Name(c.breakdanceKey));
    ok &= PutStr("Controls", "HeroicDiveKey", keys::Name(c.heroicDiveKey));
    ok &= PutInt("Dev", "NoclipImmortal", c.noclipImmortal);
    ok &= PutInt("Dev", "NoclipHidden", c.noclipHidden);
    ok &= PutStr("Controls", "RisingKickKey", keys::Name(c.risingKickKey));
    ok &= PutFloat("Controls", "CameraDistance", c.cameraDistance);
    ok &= PutInt("Controls", "MouseSteer", c.grabSteer);
    ok &= PutInt("Controls", "SteerCamera", c.steerCamera);
    ok &= PutStr("Controls", "MouseSteerKey", keys::Name(c.steerKey));
    ok &= PutStr("Controls", "SkipCutsceneKey", keys::Name(c.skipCutsceneKey));
    ok &= PutStr("Controls", "ScreenshotKey", keys::Name(c.screenshotKey));
    ok &= PutStr("Controls", "HideHudKey", keys::Name(c.hideHudKey));
    ok &= PutInt("Controls", "MouseSteerTarget", c.steerTarget);
    ok &= PutInt("Controls", "WalkMode", c.walkMode);
    ok &= PutInt("Controls", "EscBack", c.escBack);
    ok &= PutInt("Controls", "SwimInvert", c.swimInvert);
    ok &= PutFloat("Controls", "WalkSpeed", c.walkSpeed);
    ok &= PutInt("Controls", "QuickItems", c.quickItems);
    for (int i = 0; i < 4; ++i) {
        char k[16];
        snprintf(k, sizeof(k), "QuickItem%d", i + 1);
        ok &= PutStr("Controls", k, keys::Name(c.quickItemKeys[i]));
    }
    ok &= PutInt("Controls", "ItemWheelKeys", c.itemWheelKeys);
    {
        static const char* kDir[4] = {"ItemWheelUp", "ItemWheelDown", "ItemWheelLeft", "ItemWheelRight"};
        for (int i = 0; i < 4; ++i) ok &= PutStr("Controls", kDir[i], keys::Name(c.itemWheelKey[i]));
    }
    ok &= PutInt("Controls", "ItemMouse", c.itemMouse);
    ok &= PutStr("Controls", "ItemMouseKey", keys::Name(c.itemMouseKey));
    {
        char b[64];
        snprintf(b, sizeof(b), "%d,%d,%d,%d,%d", c.itemMouseDir[0], c.itemMouseDir[1], c.itemMouseDir[2], c.itemMouseDir[3], c.itemMouseDir[4]);
        ok &= PutStr("Controls", "ItemMouseButtons", b);
    }
    ok &= PutInt("Controls", "MouseLook", c.mouseCamera);
    WritePrivateProfileStringA("Controls", "MouseCamera", nullptr, g_path);  // remove the 0.2 key
    ok &= PutFloat("Controls", "MouseSensitivity", c.mouseSens);
    ok &= PutInt("Controls", "MouseInvertX", c.mouseInvertX);
    ok &= PutFloat("Controls", "CameraHold", c.mouseHold);
    ok &= PutInt("Controls", "CameraFreePitch", c.cameraFreePitch);
    ok &= PutInt("Controls", "CameraLookUp", c.cameraLookUp);
    ok &= PutInt("Controls", "MouseInLookMode", c.mouseInLook);
    ok &= PutInt("Controls", "MouseInvertY", c.mouseInvertY);
    ok &= PutFloat("Controls", "MouseSensY", c.mouseSensY);
    ok &= PutInt("Controls", "SlingMouse", c.slingMouse);
    ok &= PutFloat("Controls", "SlingSens", c.slingSens);
    ok &= PutInt("Controls", "SlingWalk", c.slingWalk);
    ok &= PutFloat("Controls", "SlingWalkSpeed", c.slingWalkSpeed);
    ok &= PutInt("Controls", "SlingWalkLegs", c.slingWalkLegs);
    ok &= PutInt("Gamepad", "XInput", c.xinput);
    ok &= PutFloat("Gamepad", "Deadzone", c.padDeadzone);
    ok &= PutFloat("Gamepad", "CameraSpeed", c.padCameraSpeed);
    ok &= PutInt("Gamepad", "InvertX", c.padInvertX);
    ok &= PutInt("Gamepad", "InvertY", c.padInvertY);
    for (int b = 0; b < xpad::kButtons; ++b) ok &= PutStr("Gamepad", xpad::ButtonName(b), xpad::ActionName(xpad::g_map[b]));

    ok &= PutInt("System", "DesktopFriendly", c.desktopFriendly);
    ok &= PutInt("System", "BackgroundAudio", c.backgroundAudio);
    ok &= PutInt("Audio", "MasterVolume", c.masterVolume);
    ok &= PutInt("Audio", "Mixer", c.audioMixer);
    ok &= PutInt("Audio", "Reverb", c.reverb);
    ok &= PutInt("Audio", "ReverbOpenSky", c.reverbOpen);
    ok &= PutFloat("Audio", "ReverbLevel", c.reverbLevel);
    ok &= PutInt("Audio", "StereoPan", c.stereoPan);
    ok &= PutInt("Audio", "Underwater", c.underwaterFilter);
    ok &= PutInt("Audio", "UnderwaterMusic", c.underwaterMusic);
    ok &= PutInt("Audio", "HiResSounds", c.hiresSounds);
    ok &= PutInt("System", "AltF4Quits", c.altF4Quits);
    ok &= PutInt("System", "PauseOnFocusLoss", c.pauseOnFocusLoss);
    ok &= PutInt("System", "SkipIntroMovies", c.skipIntros);
    ok &= PutInt("System", "SkipToBook", c.skipToBook);
    ok &= PutInt("System", "MenuStyle", c.menuTheme);
    ok &= PutInt("System", "Mods", c.mods);
    ok &= PutStr("Mods", "Packs", c.modPacks);
    ok &= PutStr("Mods", "ImportInto", c.importInto);
    ok &= PutInt("Textures", "Cache", c.texCache);
    ok &= PutInt("System", "TemporaryMapEdits", c.tempMapEdits);
    ok &= PutInt("System", "DebugFeatures", c.devFeatures);
    ok &= PutInt("System", "Branding", c.branding);
    ok &= PutInt("System", "TitleScreen", c.titleScreen);
    ok &= PutInt("System", "Splash", c.splash);
    ok &= PutInt("System", "Plugins", c.plugins);
    ok &= PutInt("System", "BookMenu", c.bookMenu);
    ok &= PutInt("System", "SkipLoadMessage", c.skipLoadMessage);
    ok &= PutInt("System", "SkipCutscenes", c.skipCutscenes);
    ok &= PutInt("Jiggle", "Enabled", c.jiggle);
    ok &= PutFloat("Jiggle", "Strength", c.jiggleStrength);
    ok &= PutInt("Jiggle", "HeadLook", c.headLook);
    ok &= PutFloat("Jiggle", "HeadLookStrength", c.headLookStrength);
    ok &= PutFloat("Jiggle", "Stiffness", c.jiggleStiffness);
    ok &= PutFloat("Jiggle", "Damping", c.jiggleDamping);
    ok &= PutInt("Jiggle", "Chest", c.chestJiggle);
    ok &= PutInt("Jiggle", "Glutes", c.gluteJiggle);
    ok &= PutInt("Jiggle", "Thighs", c.thighJiggle);
    ok &= PutInt("Jiggle", "Belly", c.bellyJiggle);
    ok &= PutInt("Movement", "Momentum", c.bhop);
    ok &= PutInt("Movement", "AirStrafe", c.bhopAirStrafe);
    ok &= PutInt("Movement", "AirControl", c.bhopAirControl);
    ok &= PutFloat("Movement", "AirAccelerate", c.bhopAirAccel);
    ok &= PutFloat("Movement", "AirStrafeCap", c.bhopAirCap);
    ok &= PutFloat("Movement", "MaxSpeed", c.bhopMaxSpeed);
    ok &= PutInt("Movement", "HoldToHop", c.bhopAutoHop);
    ok &= PutInt("Movement", "QuakeGround", c.bhopGroundModel);
    ok &= PutFloat("Movement", "GroundFriction", c.bhopFriction);
    ok &= PutFloat("Movement", "GroundAccelerate", c.bhopGroundAccel);
    ok &= PutFloat("Movement", "StopSpeed", c.bhopStopSpeed);
    ok &= PutFloat("Movement", "GlideSpeed", c.glideSpeed);
    ok &= PutFloat("Movement", "GlideFriction", c.glideFriction);
    ok &= PutInt("Movement", "AirModel", c.bhopAirModel);
    ok &= PutFloat("Movement", "QuakeAirAccelerate", c.bhopQAirAccel);
    ok &= PutFloat("Movement", "QuakeAirStopAccelerate", c.bhopQAirStop);
    ok &= PutFloat("Movement", "QuakeStrafeAccelerate", c.bhopQStrafeAccel);
    ok &= PutFloat("Movement", "QuakeAirControl", c.bhopQAirControl);
    ok &= PutInt("Movement", "DoubleJumpRedirect", c.bhopDoubleRedirect);
    ok &= PutFloat("Movement", "JumpBuffer", c.bhopJumpBuffer);
    ok &= PutFloat("Movement", "SpeedJump", c.bhopSpeedJump);
    ok &= PutInt("Movement", "RollMomentum", c.bhopRollMomentum);
    ok &= PutFloat("Movement", "HopWindow", c.bhopWindow);
    ok &= PutFloat("Movement", "HopBoost", c.bhopHopBoost);
    ok &= PutInt("Movement", "HopBoostMode", c.bhopHopBoostMode);
    ok &= PutInt("Movement", "InstantHop", c.bhopInstantHop);
    ok &= PutFloat("Movement", "HeroicHold", c.heroicHold);
    ok &= PutFloat("Movement", "AirTurn", c.bhopAirTurn);
    ok &= PutFloat("Movement", "HopPressWindow", c.bhopLateWindow);
    ok &= PutFloat("Movement", "DoubleJumpComboBoost", c.bhopDoubleBoost);
    ok &= PutInt("Movement", "RollJump", c.bhopRollJump);
    ok &= PutInt("Movement", "AirDash", c.bhopAirDash);
    ok &= PutInt("Movement", "VineClimb", c.vineClimb);
    ok &= PutInt("Gameplay", "Tutorials", c.tutorials);
    ok &= PutInt("Movement", "VineClimbButton", c.vineClimbButton);
    ok &= PutInt("Movement", "RopeKeys", c.ropeKeys);
    ok &= PutStr("Controls", "RopeUpKey", keys::Name(c.ropeUpKey));
    ok &= PutStr("Controls", "RopeDownKey", keys::Name(c.ropeDownKey));
    ok &= PutStr("Controls", "RopeModKey", keys::Name(c.ropeModKey));
    ok &= PutInt("Movement", "WaterMomentum", c.waterMomentum);
    ok &= PutFloat("Movement", "WaterGlide", c.waterGlide);
    ok &= PutFloat("Movement", "AirDashBoost", c.bhopAirDashBoost);
    ok &= PutFloat("Movement", "RollJumpBoost", c.bhopRollJumpBoost);
    ok &= PutFloat("Movement", "RollJumpComboBoost", c.bhopRollBoost);
    ok &= PutFloat("Jiggle", "ChestStrength", c.chestStrength);
    ok &= PutFloat("Jiggle", "GluteStrength", c.gluteStrength);
    ok &= PutFloat("Jiggle", "ThighStrength", c.thighStrength);
    ok &= PutFloat("Jiggle", "BellyStrength", c.bellyStrength);
    ok &= PutInt("Textures", "Dump", c.texDump);
    ok &= PutInt("Textures", "Compress", c.texCompress);
    ok &= PutInt("System", "Log", c.log);

    ok &= bindings::Save(g_path);
    return ok;
}
