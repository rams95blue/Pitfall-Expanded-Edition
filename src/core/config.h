#pragma once
#include <cstdint>

// Everything ptlefix reads from / writes to ptlefix.ini. The in-game menu edits this
// struct directly and calls SaveConfig().
// Cheats and developer tools are locked unless the launcher's "Debug and cheat features" is on.
// While the mod is in development they default to unlocked; a final build (cmake -DPTLE_FINAL=ON,
// packaged with tools/release/package.py --final, which also ships DebugFeatures=0) locks them.
#ifdef PTLE_FINAL
constexpr bool kDevFeaturesDefault = false;
#else
constexpr bool kDevFeaturesDefault = true;
#endif

struct FixConfig {
    // [Display]
    int width = 0;            // 0 = desktop resolution
    int height = 0;
    int windowMode = 1;       // 0 fullscreen, 1 borderless window
    float objectDistance = 4.0f; // multiplies the culling frustum's far plane (objects, enemies), up to drawDistance
    bool farLayerDepth = true;  // [Display] FarLayerDepth: see-through world layers drawn with no depth test get one (qol/farlayers.cpp)
    float drawDistance = 4.0f; // multiplies the 3D camera's far clip plane (1 = original, max 4)
    int renderer = 1;         // 0 = Direct3D 9, 1 = Vulkan (DXVK, dxvk\\d3d9.dll, shipped; falls back to 0)
    int fpsLimit = 75;        // frame rate cap (original 60)
    bool vsync = true;        // present interval one (off = immediate)
    bool vsyncCompositor = true; // [Display] WindowedVSync: in a window, wait for the compositor after Present instead of inside it (graphics.cpp)
    int refreshRate = 60;     // fullscreen refresh; 0 = driver default
    bool widescreen = true;   // Hor+ aspect correction
    float fovExtra = 30.0f;    // degrees added to the vertical FOV (live)
    bool cameraFade = false;  // the game fades objects that come between the camera and Harry (0x46D110)
    bool cutsceneFov = false; // cinematics keep the game's own FOV (no FovExtra)
    bool showFps = false;  // (0.58: off by default; the status panel shows the frame rate too)
    bool showTimer = false;   // speedrun-style timer without loads (overlay.cpp)
    bool showStatus = true;   // [Display] ShowStatus: the status panel (level, Harry, mods in use, fps)
    bool showHarry = true;   // Harry's state / speed / position under the FPS counter
    bool hud43 = true;        // draw the 2D HUD / menu layer in a centred 4:3 area
    bool hudCorners = true;   // HUD pieces keep their 4:3 size but sit at the screen's corners (hud.cpp)
    // [HUD]
    float hudScale = 0.65f;   // [HUD] Scale: size of the in-game HUD (1 = the game's)
    // [HUD] TopLeft .. BottomCentre: "size x y" per screen region (size times Scale, x / y in % of the
    // screen, y down). Regions: 0 top-left, 1 top-right, 2 top-centre, 3 bottom-left, 4 bottom-right, 5 bottom-centre
    float hudRegion[6][3] = {{1, 0, 0}, {1, 0, 0}, {1, 0, 0}, {1, 0, 0}, {1, 0, 0}, {1, 0, 0}};
    bool hudShowOnHealth = true;  // [HUD] ShowOnHealth: the HUD comes out on damage and healing
    int hudAutoHide = 1;      // [HUD] AutoHide: 0 = the game's HUD option, 1 = slides away when idle, 2 = always shown
    float hudHideDelay = 4.0f;// [HUD] HideDelay: seconds before an idle HUD slides away (the game's is 5)
    bool tipsHud = true;           // [HUD] TipsInHud: every tip (ours and the game's hint boxes) as a HUD note in the journal hand
    float tipSeconds = 7.0f;       // [HUD] TipSeconds: an Expanded Edition tip
    float gameTipSeconds = 7.0f;   // [HUD] GameTipSeconds: one of the game's own hints (0 = the time the game asks)
    float speedNoteSeconds = 1.2f; // [HUD] SpeedNoteSeconds: the speed note (mouse wheel / speed keys)
    float cameraNoteSeconds = 1.2f;// [HUD] CameraNoteSeconds: the camera zoom note
    float mapNoteSeconds = 12.0f;
    float tipScale = 1.0f;         // [HUD] TipScale: the tips' text size
    uint32_t tipColor = 0xFFECBE;  // [HUD] TipColor: the tips' ink (RRGGBB), TipOutline its edge
    uint32_t tipOutline = 0x281608;
    float zoneScale = 1.0f;        // [HUD] ZoneScale / ZoneColor / ZoneSeconds: a level's or area's name when you enter it, bottom centre
    uint32_t zoneColor = 0xC8A870; // (darker than the tips, like the game's own)
    uint32_t exitColor = 0xA9B4A4; // [HUD] ExitColor: "To <level>" by an exit, under the area name
    float zoneSeconds = 4.0f;  // [HUD] MapNoteSeconds: a map's note (a level's known problem, what was left out)
    int tipPlace = 1;  // [HUD] TipPlace: where tips show: 0 under the hearts (sliding in), 1 bottom centre (0.52 default)
    float tipCenterScale = 0.8f;  // [HUD] TipCenterScale: bottom-centre tips: size, ink, edge
    uint32_t tipCenterColor = 0xF2967E;
    uint32_t tipCenterEdge = 0x2A0906;
    uint32_t zoneEdge = 0x140A04;  // [HUD] ZoneEdge: the area name's edge
    float exitScale = 0.7f;  // [HUD] ExitScale: "To <level>": size, edge, seconds (ink: ExitColor)
    uint32_t exitEdge = 0x0C0A06;
    float exitSeconds = 4.0f;
    float captionScale = 0.75f;  // [HUD] CaptionScale: cinematic text (as "24 hours earlier..."): size, ink, edge, seconds (0 = as long as the game asks)
    uint32_t captionColor = 0xE4E8F2;
    uint32_t captionEdge = 0x05070C;
    float captionSeconds = 0.0f;
    float bottomMargin = 0.88f;  // [HUD] BottomTextAt: the bottom-centre texts: where the lowest one ends (0.5 .. 0.98 of the screen height), the gap between them (of a line), wrap width (of the screen), font (0 journal hand, 1 plain), edge thickness, backdrop band opacity
    float bottomGap = 0.1f;
    float bottomWidth = 0.7f;
    int bottomFont = 0;
    float bottomEdge = 1.0f;
    float bottomBackdrop = 0.0f;
    float tipReadSpeed = 0.07f;  // [HUD] TipReadSpeed: a tip stays at least 2 s + this much a character (long ones longer)
    bool tipIcons = true;  // [HUD] TipIcons: the item / move icon of a hint (the game's own, and its unused move icons) beside the text; IconScale its size
    float iconScale = 1.0f;
    bool receivedBox = true;  // [HUD] ReceivedBox: a new item or move shows in the game's own box (as the original), with the jingle
    bool pickupJingle = true;  // [HUD] PickupJingle: the game's "jingle" (heard only with the canteen) when any new item or move is received
    int pictureShape = 0;  // [Display] PictureShape: full-screen pictures (menu backgrounds, movies, loading screens) on a wide screen: 0 stretched (default), 1 fill the width (top/bottom cut), 2 4:3 with black bars
    bool hudNotes = true;     // [HUD] Notes: speed / camera notes drawn as part of the HUD (top-left, below the hearts)

    // [Graphics] TorchLight: the torch Harry holds lights what is near and casts shadows (ssao.cpp)
    bool torchLight = true;
    float torchStrength = 0.6f;    // [Graphics] TorchStrength: added brightness at the flame (0..2)
    float torchRadius = 18.0f;     // [Graphics] TorchRadius: reach in world units (Harry is ~5 tall)
    float torchShadow = 0.35f;     // [Graphics] TorchShadow: how much shadowed spots near it darken (0..1)
    // [Graphics]
    int msaa = 8;             // -1 = launcher's FSAA (2x), 0 off, 2/4/8 (clamped to what the GPU supports)
    int anisotropy = 16;      // 0/1 off
    int pauseBackdrop = 2048;    // [Display] PauseBackdrop: the paused game's picture behind the book (game 256; shadows.cpp)
    int shadowResolution = 2048; // character shadow texture (original 64); 0 = original (shadows.cpp)
    bool ao = true;           // screen-space ambient occlusion (ssao.cpp)
    float aoDistance = 140.0f;  // AO fades out by this distance (units); pixels past it skip the pass
    int aoWithMsaa = 0;       // AO + MSAA without a depth resolve: 0 use SMAA instead of MSAA (fast), 1 keep MSAA (depth copy pass)
    bool dxvkDescriptorHeap = false;  // [Graphics] DxvkDescriptorHeap: DXVK's descriptor-heap binding (newer NVIDIA drivers): off,
                                      // the hi-res water's texture layer read the wave normals through it (solid blue water, 0.47)
    bool dxvkResolveZ = true;     // [Graphics] DxvkResolveZ: DXVK reports an AMD GPU so its RESZ depth resolve works (AO + MSAA)
    int aoDepthCopy = 0;      // with MSAA: 0 auto (resolve if supported), 1 resolve (RESZ), 2 redraw
    float aoStrength = 1.0f;  // 0..2
    float aoRadius = 1.5f;    // world units (Harry is about 6 tall)
    int fxaa = 1;             // post-process anti-aliasing: 0 off, 1 only when MSAA is off, 2 always
    int aoQuality = 2;       // 0 low (6 samples), 1 medium (8), 2 high (12)
    int aaType = 0;           // post-process anti-aliasing filter: 0 FXAA, 1 SMAA (postfx.cpp)
    bool bloom = true;        // glow around bright areas (postfx.cpp; strength per map in [PostFX])
    bool colorGrading = false; // per-map colour grading ([PostFX], [PostFX.<map>])
    bool sunShafts = true;    // light shafts from the sky around the sun
    bool sharpen = false;     // contrast-adaptive sharpening
    float sharpenStrength = 0.5f;
    bool dof = false;         // depth of field in cutscenes
    int waterTextureSize = 0;       // hi-res water's texture layer (shadows.cpp): 0 = default (1024), 64 = the game's, 128..1024
    float waterClarity = 0.80f;     // [Graphics] WaterClarity: hi-res water see-through looking down (0 = opaque, as the game's): what is under it shows
    float waterWaveStrength = 0.45f; // [Graphics] WaterWaveStrength (0..1): with WaterClarity, how much the waves (past the constant small ripples) turn the water opaque again
    // [Graphics] WaterReflections (0.60, replaces WaterReflectionCull / Share / Rate): 0 every water surface's
    // reflection every frame (as up to 0.52), 1 balanced (default): only for water drawn on screen, and water at
    // one height shares one; 2 fast: also one reflection a frame, the others take turns (ssao.cpp)
    int waterReflections = 1;
    bool iceBlockLit = true;        // [Graphics] IceBlockLighting: the ice block Harry is frozen in gets his light mask (qol/icecube.cpp)
    bool waterShore = true;         // [Graphics] WaterShore: see-through water fades out by its depth at the shore, uneven, with foam (qol/water.cpp)
    float waterShoreWidth = 4.0f;   // [Graphics] WaterShoreWidth: how deep (units) the water is where it is fully there
    float waterShoreFoam = 0.10f;   // [Graphics] WaterShoreFoam: the foam line's brightness (0 = none)
    bool mudShore = true;           // [Graphics] MudShore: the mud's and quicksand's edges fade into the ground, darker (qol/water.cpp)
    float mudShoreWidth = 1.5f;     // [Graphics] MudShoreWidth: how deep (units) the mud is where it is fully there
    float mudShoreDark = 0.5f;      // [Graphics] MudShoreDark: how much darker the wet ground and the mud's rim get (0..1)
    bool wetHarry = true;           // [Graphics] WetHarry: after the water Harry drips and looks wet until he dries (qol/wet.cpp)
    float wetDryTime = 30.0f;       // [Graphics] WetDryTime: seconds until he is dry
    float wetSkin = 1.0f;           // [Graphics] WetSkin: the wet look's strength on Harry (outfit darker, skin sheen), 0 = off
    float wetTorchDryTime = 6.0f;   // [Graphics] WetTorchDryTime: seconds to dry with the torch out
    int wetDropStyle = 0;           // [Graphics] WetDropStyle: 0 the Expanded Edition's bead, 1 the game's own droplet (+ its rain splash)
    bool waterShowUnder = true;     // [Graphics] WaterShowUnder: with WaterClarity, the water writes no depth: effects drawn after it under the surface (eels, the raft's wake) show
    bool waterLimbs = true;         // [Graphics] WaterLimbs: Harry's hands and feet make ripples where they hit the water
    bool underwaterLook = true;     // [Graphics] UnderwaterLook: with the camera under the water, the picture tinted and murky (postfx.cpp)
    int waterLayerMix = 0;          // [Graphics] WaterLayerMix: the texture layer 0 read once, 1 read twice pushed by the waves (0.43-0.49: solid blue on NVIDIA + DXVK), 2 read twice at fixed scales (0.50: blue on NVIDIA too), 3 (0.52) as 2 with both coordinates from the vertex shader (no dependent read: fine on NVIDIA)
    int waterReflectionSize = 2048; // hi-res water reflection target (original 512; water.cpp), texture layer up to 1024 (shadows.cpp)
    bool rtDepthFix = true;   // matching depth buffer for the game's render surfaces (ssao.cpp)
    bool aoDebugView = false; // [Debug] AOView: show the occlusion alone

    // [Game] launcher options, -1 = keep whatever the launcher/registry says. Defaults are the
    // highest quality, except hi-res water, which breaks some effects and is left to the launcher.
    int shadows = 1;          // "Detailed shadows"
    int hiResWater = 1;       // "Enable hi-res water" (shader model 3); see water.cpp for the fix
    bool waterFix = true;     // patches with flowing water / moving ripples fall back to the original water
    bool waterShader = true;  // improved hi-res water pixel shader (sun glint, Schlick Fresnel)
    float waterGlint = 0.2f;
    float waterSplash = 1.5f;     // hi-res water: a splash's (ripple, wake) size in world units (0 = the game's own: a square pit)
    int waterDetail = 8;          // hi-res water simulation grid multiplier (1 original, 2 double, up to 1024 cells)      // sun glint strength in the improved water shader (0 = none)
    int fog = 1;              // hidden in the launcher (part of the intended look)
    int particles = 1;        // hidden
    int hqModels = 1;         // hidden "High quality models"
    int distClip = 0;         // hidden "Enable distance clipping" (off = nothing pops in early)
    int distance = 100;       // hidden slider 1..100 (far plane = dist*5+95, only with clipping)

    // [Controls]
    bool overrideBindings = true;  // use the [Keyboard] section instead of the launcher's keys
    uint8_t menuKey = 0x3B;        // F1
    uint8_t walkKey = 0x3A;        // CapsLock
    bool escBack = true;
    bool swimInvert = false;       // [Controls] SwimInvert: keep the game's plane-like up/down under water           // [Controls] EscBack: Esc goes Back in the book menus (input.cpp BookKeys)
    float cameraDistance = 14.0f;  // [Controls] CameraDistance: Harry's follow camera distance everywhere (the zoom keys multiply it); 0 = the game's own per area
    bool steerCamera = false;      // [Controls] SteerCamera: the camera keeps turning while the steer key moves Harry's hands (off: locked)
    bool grabSteer = true;         // hold steerKey: mouse motion steers Harry (ledges, vines, grabs)
    uint8_t steerKey = 0xF3;       // Mouse3 (middle)
    int steerTarget = 0;           // 0 = Harry's hands (right stick), 1 = movement (left stick)
    int walkMode = 1;              // 0 toggle, 1 hold
    float walkSpeed = 0.70f;       // stick magnitude while walking
    bool speedWheel = true;      // speed keys set the movement speed (Splinter Cell style)
    float speedWheelStep = 0.1f;   // per press / wheel notch
    uint8_t speedUpKey = 0xF6;     // WheelUp
    uint8_t speedDownKey = 0xF7;   // WheelDown
    uint8_t zoomInKey = 0x2C;      // Z: camera closer
    uint8_t zoomOutKey = 0x2D;     // X: camera farther (both together: back to 1.0x)
    uint8_t breakdanceKey = 0x30;  // B: breakdance strike (crouch + heroic) in one key (0 = none)
    uint8_t risingKickKey = 0x22;  // G: rising kick (charge a strike + jump) in one key (0 = none)
    float zoomStep = 0.0f;         // 0 = smooth while held, else distance change per press
    bool quickItems = true;
    bool itemMouse = true;         // hold itemMouseKey: mouse buttons work Harry's hands (use / throw the item)
    uint8_t itemMouseKey = 0x38;   // LAlt
    int itemMouseDir[5] = {1, 2, 0, 3, 5};  // per mouse button 1..5: 0 nothing, 1 up, 2 down, 3 left, 4 right, 5 circle
    uint8_t quickItemKeys[4] = {0x02, 0x03, 0x04, 0x05};  // 1 2 3 4
    bool itemWheelKeys = true;     // [Controls] ItemWheelKeys: while Toggle Item is held, these keys are the item directions
    uint8_t itemWheelKey[4] = {0x11, 0x1F, 0x1E, 0x20};  // up, down, left, right: W S A D
    bool mouseCamera = true;       // mouse look on the follow camera (ini: MouseLook)
    float mouseSens = 1.0f;
    bool mouseInvertX = false;
    bool cameraFreePitch = true;   // [Controls] CameraFreePitch: look nearly straight up / down
    bool cameraLookUp = true;      // [Controls] CameraLookUp: past the lowest pitch the view tilts up (the camera stays put)
    float mouseHold = 3.0f;        // seconds the camera stays put after mouse/stick input
    bool mouseInLook = true;       // mouse turns the first-person Look / sling-aim view
    bool mouseInvertY = false;
    float mouseSensY = 1.0f;       // [Controls] MouseSensY: vertical sensitivity relative to horizontal
    bool slingMouse = true;        // [Controls] SlingMouse: the mouse aims the sling directly; its buttons fire without the item key
    bool slingWalk = true;         // [Controls] SlingWalk: the movement keys walk while aiming the sling (the mouse aims)
    bool slingWalkLegs = true;     // [Controls] SlingWalkLegs: Harry's walk cycle on his legs while he walks with the sling up
    float slingWalkSpeed = 9.0f;   // [Controls] SlingWalkSpeed: units per second (run is 22)
    float slingSens = 1.0f;        // [Controls] SlingSens: sling aim sensitivity (times MouseSens)
    bool xinput = true;            // native Xbox/XInput controller (hides the DirectInput pad)
    float padDeadzone = 0.24f;
    float padCameraSpeed = 1.0f;   // right stick camera turn speed
    bool padInvertX = false;
    bool padInvertY = false;

    // [System]
    bool desktopFriendly = true;
    bool backgroundAudio = false;
    int masterVolume = 100;       // [Audio] 0..100, this program's volume in the Windows mixer (audio.cpp)
    bool audioMixer = true;       // [Audio] Mixer: the game's effect buffers are mixed by ptlefix (dsmix.cpp)
    bool reverb = true;
    bool reverbOpen = true;       // [Audio] ReverbOpenSky: less reverb where the view is open sky (dsmix.cpp, ssao.cpp)           // [Audio] Reverb: environment reverb per map (needs Mixer)
    float reverbLevel = 1.0f;     // [Audio] ReverbLevel 0..2
    bool stereoPan = true;        // [Audio] StereoPan: left/right placement the PC port averaged away
    bool underwaterFilter = true; // [Audio] Underwater: muffled sound while Harry dives (needs Mixer)
    bool underwaterMusic = true;  // [Audio] UnderwaterMusic: the music muffled too (musicfx.cpp)
    int engineHeapMB = 192;       // [System] EngineHeapMB: the engine's own memory block (original 92; enginemem.cpp)
    bool hiresSounds = true;      // [Audio] HiResSounds: mods\sounds\<hash>.wav replace effects (needs Mixer, hisound.cpp)
    int soundCacheMB = 160;       // [Audio] SoundCacheMB: memory kept for hi-res effects
    bool altF4Quits = true;
    bool pauseOnFocusLoss = true;
    bool branding = true;         // "Expanded Edition" on the main menu, painted onto the game's texture
    int splash = 0;               // [System] Splash: the picture at launch (Data\Splash.arc): 0 the PC's, 1 Xbox prototype's title, 2 PlayStation demo's, 3 Wii's, 4 mods\ports\splash_custom.png
    int titleScreen = 0;          // [System] TitleScreen: 0 the PC's (default 0.57), 1 the Xbox prototype's "Pitfall Harry" (imported)
    bool devFeatures = kDevFeaturesDefault;  // cheats and developer tools (noclip, object editor...) (launcher: System)
    bool tempMapEdits = false;    // story map edits (F1 > Objects) are deleted when the game closes
    bool mods = true;             // load Game\\mods\\data overlays (tools/arc/modpack.py)
    bool plugins = true;          // load Game\\mods\\plugins\\*.dll (sdk/ptlefix_sdk.h)
    bool bookMenu = true;     // EXPANDED EDITION page in the game's own Options (bookmenu.cpp)
    int menuTheme = 0;            // 0 = journal (game look), 1 = dark
    bool skipIntros = true;       // skip the four startup logo movies
    bool skipToBook = false;      // [System] SkipToBook: past the intro reel, the title movie and the title screen to the book menu
    bool skipLoadMessage = true;  // no "Load successful" box to confirm after loading a game
    int skipCutscenes = 0;        // 0 play, 1 skip in-engine cutscenes, 2 also the story movies (cutscenes.cpp)
    uint8_t screenshotKey = 0x58;  // F12: PNG in Game\\screenshots (screenshot.cpp)
    uint8_t hideHudKey = 0x44;     // F10: hide / show the HUD
    uint8_t skipCutsceneKey = 0x39; // key (DIK) that skips the current cutscene / story movie (Space; 0 = none)
    bool jiggle = true;           // secondary motion on hair / backpack flap / sling
    float jiggleStrength = 1.0f;  // scales the maximum sway
    bool headLook = true;         // [Jiggle] HeadLook: Harry turns his head where the camera looks (headlook.cpp)
    float headLookStrength = 1.0f; // [Jiggle] HeadLookStrength 0..1
    float jiggleStiffness = 55.0f; // spring constant (live)
    float jiggleDamping = 5.0f;   // (live)
    bool jiggleView = false;      // draw every spring on screen (not saved)
    // momentum movement (bhop.cpp)
    bool bhop = true;
    bool bhopAirStrafe = true;
    bool bhopAirControl = true;   // the game's air control fades in below run speed (platforming)
    float bhopAirAccel = 10.0f;   // Source sv_airaccelerate-like
    float bhopAirCap = 2.0f;      // units/s gained per strafe direction (Source: 30 of 320 = 2.06 of 22)
    float bhopMaxSpeed = 0.0f;    // x run speed; 0 = no limit
    bool bhopAutoHop = false;      // holding Jump through a landing at run speed or faster hops (HoldToHop)
    float bhopJumpBuffer = 0.15f; // seconds a Jump press before landing still counts
    float bhopSpeedJump = 0.0f;   // extra jump height per run speed above running speed
    bool bhopRollMomentum = true; // ball roll starts at and hands back the current speed
    // ground and air formulas (Quake 3 / CPMA bg_pmove.c, Source gamemovement.cpp)
    bool bhopGroundModel = true;  // walkrun uses Quake friction + acceleration instead of the game's easing
    float bhopFriction = 6.0f;    // pm_friction (Quake 6, Source sv_friction 4)
    float bhopGroundAccel = 10.0f; // pm_accelerate (Quake 10, CPMA 15, Source 10 / CS:GO 5.5)
    float bhopStopSpeed = 0.3125f; // pm_stopspeed as a fraction of run speed (100 of 320)
    float glideSpeed = 1.3f;      // [Movement] GlideSpeed: above this (x run speed) the ground friction drops to GlideFriction: Harry coasts (0 = off)
    float glideFriction = 0.08f;  // [Movement] GlideFriction: the ground friction kept while gliding (fraction)
    int bhopAirModel = 0;         // 0 Source (AirAccelerate), 1 Quake/CPMA (+air control and A/D strafe)
    float bhopQAirAccel = 1.0f;   // pm_airaccelerate
    float bhopQAirStop = 2.5f;    // cpm_airstopaccelerate (pulling against the motion)
    float bhopQStrafeAccel = 70.0f; // cpm_strafeaccelerate (sideways keys only, wish speed capped at AirStrafeCap)
    float bhopQAirControl = 150.0f; // cpm_aircontrol (forward/back only: turn the velocity toward the camera)
    bool bhopDoubleRedirect = true; // the double jump turns the whole speed toward the direction held
    float bhopWindow = 0.25f;     // seconds after landing a jump still counts as a hop
    float bhopHopBoost = 0.1f;    // speed added per chained hop (mode 1: x run speed, HL2-style; mode 0: fraction of the speed)
    int bhopHopBoostMode = 1;     // [Movement] HopBoostMode
    bool bhopInstantHop = true;   // hops skip the crouch-before-jump animation
    float heroicHold = 0.0f;      // [Movement] HeroicHold: Jump held this long while sprinting = the heroic dive (0 = off: the game's own, Jump while sprinting)
    bool noclipImmortal = true;    // [Dev] NoclipImmortal: while flying (noclip), nothing hurts Harry
    bool noclipHidden = true;      // [Dev] NoclipHidden: while flying, enemies don't see him (the beasts' "Harry safe from me", +0x669)
    uint8_t heroicDiveKey = 0x14; // [Controls] HeroicDiveKey: the heroic dive in one key, without sprinting (T; 0 = none)
    float bhopAirTurn = 2.5f;     // rad/s the velocity follows the wanted direction at speed
    float bhopLateWindow = 0.0f;  // a Jump press this close to landing buffers a hop instead of a double jump
    float bhopDoubleBoost = 2.5f; // hop boost multiplier right after a double jump
    bool bhopRollJump = true;     // Jump while ball-rolling jumps out with the roll's speed
    float bhopRollJumpBoost = 0.1f;
    float bhopRollBoost = 1.5f;   // hop boost multiplier for the hop after a roll-jump
    bool tutorials = true;        // tip boxes for the Expanded Edition's controls (tutorials.cpp)
    bool vineClimb = true;        // the vine climb button stops a swing so up/down climb (bhop.cpp)
    int vineClimbButton = 0x10;   // controller button bit (0x10 Crouch, 0x20 Run, 0x02 Sneak, 0x01 Look; 0 = no button needed)
    bool ropeKeys = true;         // RopeUpKey / RopeDownKey slide Harry up and down vines (bhop.cpp)
    uint8_t ropeUpKey = 0x11;     // W (DIK)
    uint8_t ropeDownKey = 0x1F;   // S
    uint8_t ropeModKey = 0x1D;    // LCtrl: held on a vine, RopeUp/DownKey climb (0 = they always do)
    bool waterMomentum = true;    // keep the speed Harry hits the water with (bhop.cpp)
    float waterGlide = 1.5f;      // seconds for the carried speed to halve
    bool bhopAirDash = true;      // the shaman's Super Run, pressed in the air: a dash (once per jump)
    float bhopAirDashBoost = 0.25f; // dash speed: at least Super Run speed, +this fraction of the current
    bool chestJiggle = true;      // soft-body chest for female models without chest bones
    float chestStrength = 1.0f;
    bool gluteJiggle = true;      // same soft-body spring on the hips/glutes
    float gluteStrength = 1.0f;
    bool thighJiggle = true;      // subtle: thighs, each following its thigh bone
    float thighStrength = 1.0f;
    bool bellyJiggle = true;      // subtle: belly, following the lower spine
    float bellyStrength = 1.0f;
    bool texDump = false;         // write new textures to textures\dump
    bool texCompress = false;      // PNG replacements -> DXT1/5 when loaded
    bool texCache = true;         // keep compressed PNG replacements in textures\cache (modroots / textures.cpp)
    char modPacks[1024] = "";     // [Mods] Packs: pack folders in priority order, "-name" = off (modroots.h)
    char importInto[64] = "";     // [Mods] ImportInto: the pack the launcher's imports write to ("" = the loose folders)
    bool log = true;

    // [Debug] (read-only, not written by the menu)
    bool debugOpenMenu = false;   // open the menu on the first frame
    int debugDumpEvery = 0;       // dump every Nth presented frame to ptlefix_frame_NNNN.bmp
    int debugDumpMax = 0;         // stop after this many dumps
    int debugDumpStart = 0;       // skip this many frames first
    bool debugInputLog = false;
    bool debugTrace = false;      // [Debug] Trace: diagnostic trace to ptlefix_trace.log (diag.cpp)
    bool verbose = false;         // [Debug] Verbose: everything to ptlefix_verbose.log (verbose.cpp)
    bool debugLoadProfile = false; // [Debug] LoadProfile: sample the threads during level loads (loadprof.cpp; Verbose does too)
    bool texBackground = false;    // [Textures] Background: replacements read on a worker thread
    bool debugDumpKey = false;    // F11 dumps the current frame   // log mouse message counts + ImGui io state once per second
};

extern FixConfig g_cfg;
extern const char* const kHudRegionKeys[6];  // [HUD] key per region
// True once ptlefix has verified it is inside the supported game exe and patched it.
// False in the overlay test host: nothing may touch game addresses then.
extern bool g_gameAttached;

void LoadConfig(const char* iniPath);
bool SaveConfig();
const char* ConfigPath();
