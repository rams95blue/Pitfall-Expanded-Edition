// Tutorial boxes for the Expanded Edition's own controls, shown in the game's own hint box.
//
// The game's hints ("Hold [Crouch] to Roll!") are rows of the DialogStrings table of ui.qdp (16-byte
// rows: +0 ELocString* text with <prompt cmd=JUMP> button icons and <justify align=center> markup,
// +4 a sound/hash, +8 the box type). Scripts show one with QueueDialogHint (0x5411D0), which marks
// it seen in the save-game variables and calls the main game's QueueDialog (EMainGame vf 0x1C,
// 0x51AF90, thiscall(char** name, bool, bool, float seconds); -1 = until dismissed). QueueDialog
// looks the name up through FindRow (0x63A8D0, hooked in bookmenu.cpp), so rows named "ee.hint.*"
// are served from here: clones of "a70 roll hint" with our text.
//
// Each tip shows once (remembered in [Tutorials] of ptlefix.ini); Gameplay > "Show the tips again"
// resets them. [Gameplay] Tutorials=0 turns them off.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../input/bindings.h"
#include "../input/keys.h"
#include "diag.h"

namespace overlay { bool IsOpen(); }
namespace dev { int NoclipKey(); int SaveKey(); int LoadKey(); }
namespace levels { bool InLevel(); }

namespace tutorials {
namespace {

struct Tip {
    const char* id;       // row name after "ee.hint."
    const wchar_t* text;  // the game's markup
};

// prompt names seen in the game's own hints: JUMP, CROUCH, STRIKE, SNEAK, SWIM, HEROIC_SHIFT,
// "prompt left analog stick lr", "prompt right analog stick ud"...
const Tip kTips[] = {
    {"bhop", L"<justify align = center>Jump right as you land to keep your speed!<br>Hold<prompt cmd=JUMP>to keep hopping."},
    {"strafe", L"<justify align = center>In the air, hold<prompt cmd=\"prompt left analog stick lr\">and turn the camera the same way<br>to gain speed!"},
    {"rolljump", L"<justify align = center>While rolling, press<prompt cmd=JUMP>to hop.<br>Let go of<prompt cmd=CROUCH>in the air to fly out with the roll's speed!"},
    {"airdash", L"<justify align = center>Press<prompt cmd=HEROIC_SHIFT>in the air to Dash forward!<br>Once per jump."},
    {"vineclimb", L"<justify align = center>Hold<prompt cmd=CROUCH>and push up or down<br>to climb while swinging!"},
    {"feature", L""},  // a feature that was just turned on (FeatureTick): text set at run time
};

struct Row {
    const wchar_t* text;  // ELocString
    std::vector<uint8_t> bytes;
    void* from = nullptr;
};
std::vector<Row>& Rows() {
    static std::vector<Row> rows(sizeof(kTips) / sizeof(kTips[0]));
    return rows;
}

bool g_seenLoaded = false;
std::vector<bool> g_seen;

void LoadSeen() {
    if (g_seenLoaded) return;
    g_seenLoaded = true;
    g_seen.assign(sizeof(kTips) / sizeof(kTips[0]), false);
    for (size_t i = 0; i < g_seen.size(); ++i) g_seen[i] = GetPrivateProfileIntA("Tutorials", kTips[i].id, 0, ConfigPath()) != 0;
}

int Index(const char* id) {
    for (size_t i = 0; i < sizeof(kTips) / sizeof(kTips[0]); ++i)
        if (!std::strcmp(kTips[i].id, id)) return static_cast<int>(i);
    return -1;
}

double g_lastShown = 0;
double Now() { return GetTickCount() / 1000.0; }

// ---- "feature on" tips: when a feature with its own keys gets turned on (F1, the book, or the
// launcher before this start), its keys are shown once in the game's hint box. The on/off state the
// player last saw is kept in [Tutorials] Features, so a feature turned on in the launcher shows too.
// The row's ELocString points at this buffer, which never moves: the text used to be a std::wstring
// whose buffer was freed when the next tip replaced it, so every tip after the first could show an
// empty box (the game kept reading the old pointer).
wchar_t g_featureText[1024] = L"";
const wchar_t* FeatureText() { return g_featureText; }
void SetFeatureText(const std::wstring& t) {
    const size_t n = t.size() < 1023 ? t.size() : 1023;
    std::wmemcpy(g_featureText, t.data(), n);
    g_featureText[n] = 0;
}
std::vector<std::wstring> g_featureQueue;

std::wstring W(const char* s) {
    std::wstring w;
    for (; s && *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
std::wstring Key(uint8_t dik) { return W(keys::Name(dik)); }
std::wstring Vk(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, static_cast<wchar_t>(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    return L"?";
}
const wchar_t* const kCenter = L"<justify align = center>";

struct Feature {
    bool* flag;
    std::wstring (*text)();
};
const Feature* Features(size_t* n) {
    static const Feature f[] = {
        {&g_cfg.devFeatures, [] { return std::wstring(kCenter) + L"Developer keys on!<br>" + Vk(dev::NoclipKey()) + L": noclip,  " +
                                         Vk(dev::SaveKey()) + L": save your spot,  " + Vk(dev::LoadKey()) + L": go back to it."; }},
        {&g_cfg.showTimer, [] { return std::wstring(kCenter) + L"Speedrun timer on.<br>Reset it in the F1 menu > Display."; }},
        {&g_cfg.speedWheel, [] { return std::wstring(kCenter) + L"Speed control on!<br>" + Key(g_cfg.speedUpKey) + L" / " + Key(g_cfg.speedDownKey) +
                                        L" set Harry's speed."; }},
        {&g_cfg.itemMouse, [] { return std::wstring(kCenter) + L"Hold " + Key(g_cfg.itemMouseKey) + L" and click<br>to use your item!"; }},
        {&g_cfg.ropeKeys, [] { return std::wstring(kCenter) + L"On vines and ropes, " + Key(g_cfg.ropeUpKey) + L" and " + Key(g_cfg.ropeDownKey) +
                                      L"<br>slide Harry up and down."; }},
        {&g_cfg.mouseCamera, [] { return std::wstring(kCenter) + L"Mouse look on!<br>Move the mouse to turn the camera."; }},
        {&g_cfg.grabSteer, [] { return std::wstring(kCenter) + L"Hold " + Key(g_cfg.steerKey) + L" and move the mouse<br>to steer Harry hanging or swinging."; }},
        {&g_cfg.waterMomentum, [] { return std::wstring(kCenter) + L"Dive in fast:<br>Harry keeps his speed in the water."; }},
    };
    *n = sizeof(f) / sizeof(f[0]);
    return f;
}
uint32_t g_featureSeen = 0;
bool g_featureInit = false;

// ---- tips in context: the first time Harry does something (his state, see docs/harry_states.txt),
// the Expanded Edition's keys for it, with the keys actually bound. Each shows once ([Tutorials]
// ctx.<id>), through the same dynamic row as the feature tips.
std::wstring Act(int slot) {  // a game action's key (bindings), e.g. Look
    const bindings::Bind& b = bindings::g_binds[slot];
    return b.primary ? Key(b.primary) : L"?";
}
std::wstring MouseFor(int dir) {  // which mouse button does an item direction (ItemMouseButtons)
    static const wchar_t* kBtn[5] = {L"left click", L"right click", L"middle click", L"Mouse4", L"Mouse5"};
    for (int i = 0; i < 5; ++i)
        if (g_cfg.itemMouseDir[i] == dir) return kBtn[i];
    return L"";
}
int16_t g_prevState = -1;
bool HasHeroic(int off) {  // Harry owns a heroic upgrade (+0x1904 .. +0x192C)
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    return h >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(h + off), 4) && *reinterpret_cast<const uint32_t*>(h + off) != 0;
}
// Harry owns an inventory item: the item table 0x8EEB94 (9 x 0x1C: +0 item, +4 name); the item's
// vf +0x38 gives its record, +0x14 = owned (what the item's Add, 0x5076F0, sets)
bool OwnsItem(const char* name) {
    for (int i = 0; i < 9; ++i) {
        const uintptr_t row = 0x8EEB94 + i * 0x1C;
        const char* n = *reinterpret_cast<const char* const*>(row + 4);
        if (!n || IsBadReadPtr(n, 8) || std::strcmp(n, name)) continue;
        void* item = *reinterpret_cast<void* const*>(row);
        if (!item || IsBadReadPtr(item, 4)) return false;
        const uintptr_t vt = *static_cast<const uintptr_t*>(item);
        if (vt < 0x800000 || vt > 0x960000 || IsBadReadPtr(reinterpret_cast<void*>(vt + 0x38), 4)) return false;
        const uintptr_t fn = *reinterpret_cast<const uintptr_t*>(vt + 0x38);
        if (fn < 0x401000 || fn > 0x800000) return false;
        const auto rec = reinterpret_cast<const uint8_t*>(reinterpret_cast<void*(__thiscall*)(void*)>(fn)(item));
        return rec && !IsBadReadPtr(rec + 0x14, 4) && *reinterpret_cast<const uint32_t*>(rec + 0x14) != 0;
    }
    return false;
}
bool LeftCinematic() { return g_prevState == 118; }  // Harry just came out of a cutscene
struct Ctx {
    const char* id;
    bool (*when)(int16_t state, float inLevel);  // state now, seconds in this level
    std::wstring (*text)();
};
const Ctx* Contexts(size_t* n) {
    static const Ctx c[] = {
        // the item wheel, once Harry has the gas mask (the first item past the wheel's first row, which
        // only the keys input.cpp adds to the swap dialog can reach), at a calm moment
        {"ctx.itemwheel", [](int16_t s, float) { return (s == 0 || s == 8) && OwnsItem("gasmask"); },
         [] {
             // the item wheel keys (W A S D by default), else the item direction keys (the arrows)
             const std::wstring dirs = g_cfg.itemWheelKeys ? Key(g_cfg.itemWheelKey[0]) + L" " + Key(g_cfg.itemWheelKey[2]) + L" " +
                                                                 Key(g_cfg.itemWheelKey[1]) + L" " + Key(g_cfg.itemWheelKey[3])
                                                           : Act(4) + L" " + Act(6) + L" " + Act(5) + L" " + Act(7);
             return std::wstring(kCenter) + L"Hold " + Act(18) + L" + " + dirs + L" to open the item wheel,<br>then " + dirs + L" pick the item<br>(the gas mask too).";
         }},
        {"ctx.quickitems", [](int16_t s, float) { return g_cfg.quickItems && (s == 23 || s == 24); },
         [] { return std::wstring(kCenter) + L"Quick items: " + Key(g_cfg.quickItemKeys[0]) + L" " + Key(g_cfg.quickItemKeys[1]) + L" " +
                     Key(g_cfg.quickItemKeys[2]) + L" " + Key(g_cfg.quickItemKeys[3]) + L" pick an item at once<br>(like " + Act(18) +
                     L" + a direction). Hold one to swap<br>the item in that slot (gas mask, shield...)."; }},
        {"ctx.itemmouse", [](int16_t s, float) { return g_cfg.itemMouse && s == 24 && !MouseFor(1).empty(); },
         [] { return std::wstring(kCenter) + L"Hold " + Key(g_cfg.itemMouseKey) + L": " + MouseFor(1) + L" = item up" +
                     (MouseFor(2).empty() ? L"" : L", " + MouseFor(2) + L" = down") + L".<br>Hold to aim, let go to throw."; }},
        {"ctx.throw", [](int16_t s, float) { return g_cfg.itemMouse && (s == 74 || s == 75); },
         [] {
             if (g_cfg.slingMouse && !MouseFor(1).empty()) return std::wstring(kCenter) + L"Hold " + MouseFor(1) + L" to aim, let go to throw.";
             return std::wstring(kCenter) + L"Hold the button to aim, let go to throw<br>(" + Key(g_cfg.itemMouseKey) + L" + mouse works too).";
         }},
        {"ctx.slingaim", [](int16_t s, float) { return (g_cfg.slingMouse || g_cfg.mouseInLook) && s == 19; },
         [] {
             const std::wstring fire = g_cfg.slingMouse && g_cfg.itemMouse && !MouseFor(1).empty() ? MouseFor(1) : L"the item key";
             return std::wstring(kCenter) + L"Aim with the mouse" + (g_cfg.slingWalk ? L", walk with the keys" : L"") + L".<br>Hold " + fire +
                    L" to charge, let go to shoot (" + Act(10) + L" punches).";
         }},
        {"ctx.breakdance", [](int16_t s, float) { return g_cfg.breakdanceKey && s == 22 && HasHeroic(0x1914); },
         [] { return std::wstring(kCenter) + Key(g_cfg.breakdanceKey) + L": breakdance strike in one key<br>(crouch + " + Act(11) + L")."; }},
        {"ctx.risingkick", [](int16_t s, float) { return g_cfg.risingKickKey && (s == 39 || s == 40); },
         [] { return std::wstring(kCenter) + Key(g_cfg.risingKickKey) + L": rising kick in one key<br>(charged " + Act(10) + L" + " + Act(8) + L")."; }},
        {"ctx.look", [](int16_t s, float) { return g_cfg.mouseInLook && s == 45; },
         [] { return std::wstring(kCenter) + L"While " + Act(12) + L" is held,<br>the mouse looks around."; }},
        {"ctx.icepicks2", [](int16_t s, float) { return s == 56; },
         [] { return std::wstring(kCenter) + L"Ice wall: the movement keys swing the picks, one stroke a press<br>(up, down, sideways); the picks take turns by themselves."; }},
        {"ctx.icepick", [](int16_t s, float) { return g_cfg.itemMouse && (s == 56 || s == 93) && !MouseFor(5).empty(); },
         [] { return std::wstring(kCenter) + L"Ice picks: hold " + Key(g_cfg.itemMouseKey) + L" and press " + MouseFor(5) +
                     L"<br>to spin them."; }},
        {"ctx.vine", [](int16_t s, float) { return g_cfg.ropeKeys && (s == 57 || s == 73); },
         [] { return std::wstring(kCenter) + (g_cfg.ropeModKey ? L"Hold " + Key(g_cfg.ropeModKey) + L": " : std::wstring()) + Key(g_cfg.ropeUpKey) +
                     L" / " + Key(g_cfg.ropeDownKey) + L" climb the vine." +
                     (g_cfg.grabSteer ? L"<br>Hold " + Key(g_cfg.steerKey) + L" and move the mouse to swing." : L""); }},
        {"ctx.hanging", [](int16_t s, float) { return g_cfg.grabSteer && (s == 21 || s == 13); },
         [] { return std::wstring(kCenter) + L"Hanging: hold " + Key(g_cfg.steerKey) + L" and move the mouse<br>to reach and grab."; }},
        {"ctx.swim", [](int16_t s, float) { return g_cfg.waterMomentum && s == 54; },
         [] { return std::wstring(kCenter) + L"Jump in at speed and Harry glides on<br>before his swim strokes take over."; }},
        {"ctx.shield", [](int16_t s, float) { return s == 101; },
         [] { return std::wstring(kCenter) + L"Shield up: " + Act(10) + L" bashes, " + Act(8) + L" jumps.<br>The shield jump keeps your speed."; }},
        {"ctx.walk", [](int16_t s, float t) { return s == 8 && t > 45.0f; },
         [] { return std::wstring(kCenter) + (g_cfg.walkMode ? L"Hold " : L"Press ") + Key(g_cfg.walkKey) + L" to walk." +
                     (g_cfg.speedWheel ? L"<br>" + Key(g_cfg.speedUpKey) + L" / " + Key(g_cfg.speedDownKey) + L" set Harry's speed." : L""); }},
        {"ctx.doublejump", [](int16_t s, float) { return g_cfg.bhop && g_cfg.bhopDoubleRedirect && s == 27; },
         [] { return std::wstring(kCenter) + L"Double jump: hold a direction<br>and all your speed turns that way."; }},
        {"ctx.ballroll", [](int16_t s, float) { return g_cfg.bhop && g_cfg.bhopRollMomentum && s == 99; },
         [] { return std::wstring(kCenter) + (g_cfg.bhopRollJump ? L"The roll keeps your running speed;<br>" + Act(8) + L" jumps out of it." : std::wstring(L"The roll keeps your running speed<br>and hands it back when you stand up.")); }},
        {"ctx.cutscene", [](int16_t s, float) { return g_cfg.skipCutsceneKey && s != 118 && LeftCinematic(); },
         [] { return std::wstring(kCenter) + L"Press " + Key(g_cfg.skipCutsceneKey) + L" to skip a cutscene<br>or a story movie."; }},
        {"ctx.menu", [](int16_t s, float t) { return (s == 0 || s == 8) && t > 20.0f; },
         [] { return std::wstring(kCenter) + L"F1: the Expanded Edition settings<br>(also Options > EXPANDED EDITION)."; }},
        {"ctx.camera", [](int16_t s, float t) { return s == 0 && t > 90.0f; },
         [] { return std::wstring(kCenter) + Key(g_cfg.zoomInKey) + L" / " + Key(g_cfg.zoomOutKey) + L" zoom the camera.<br>" +
                     Key(g_cfg.screenshotKey) + L" screenshot, " + Key(g_cfg.hideHudKey) + L" hide the HUD."; }},
    };
    *n = sizeof(c) / sizeof(c[0]);
    return c;
}
std::vector<bool> g_ctxSeen;
DWORD g_levelSince = 0;
uintptr_t g_levelSeen = 0;
void ContextTick() {
    size_t n = 0;
    const Ctx* c = Contexts(&n);
    if (g_ctxSeen.size() != n) {
        g_ctxSeen.assign(n, false);
        for (size_t i = 0; i < n; ++i) g_ctxSeen[i] = GetPrivateProfileIntA("Tutorials", c[i].id, 0, ConfigPath()) != 0;
    }
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return;
    if (h != g_levelSeen) g_levelSeen = h, g_levelSince = GetTickCount();  // a new Harry: a new level
    const int16_t st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
    const float t = (GetTickCount() - g_levelSince) / 1000.0f;
    for (size_t i = 0; i < n; ++i) {
        if (g_ctxSeen[i] || !c[i].when(st, t)) continue;
        g_ctxSeen[i] = true;
        WritePrivateProfileStringA("Tutorials", c[i].id, "1", ConfigPath());
        g_featureQueue.push_back(c[i].text());
        LOG("tutorials: %s queued", c[i].id);
        break;
    }
    g_prevState = st;
}

}  // namespace

// bookmenu.cpp's FindRow hook: "ee.hint.<id>" in DialogStrings. `templ` is the row of a game hint.
void* ServeRow(const char* name, const void* templ, uint32_t rowSize) {
    if (std::strncmp(name, "ee.hint.", 8) || !templ) return nullptr;
    const int i = Index(name + 8);
    if (i < 0) return nullptr;
    Row& r = Rows()[static_cast<size_t>(i)];
    if (r.from != templ || r.bytes.size() != rowSize) {
        r.from = const_cast<void*>(templ);
        r.bytes.assign(static_cast<const uint8_t*>(templ), static_cast<const uint8_t*>(templ) + rowSize);
        r.text = kTips[i].text;
        if (!std::strcmp(kTips[i].id, "feature")) r.text = FeatureText();
        if (!std::strcmp(kTips[i].id, "bhop") && !g_cfg.bhopAutoHop)  // no hold-to-hop: press each time
            r.text = L"<justify align = center>Jump right as you land to keep your speed!<br>Press<prompt cmd=JUMP>on each landing to keep hopping.";
        if (!std::strcmp(kTips[i].id, "vineclimb")) {  // the button chosen in Gameplay > Vines
            switch (g_cfg.vineClimbButton) {
                case 0x20: r.text = L"<justify align = center>Hold<prompt cmd=HEROIC_SHIFT>and push up or down<br>to climb while swinging!"; break;
                case 0x02: r.text = L"<justify align = center>Hold<prompt cmd=SNEAK>and push up or down<br>to climb while swinging!"; break;
                case 0x01: r.text = L"<justify align = center>Hold<prompt cmd=LOOK_AROUND>and push up or down<br>to climb while swinging!"; break;
                case 0: r.text = L"<justify align = center>Push up or down to climb, even while swinging!"; break;
                default: break;
            }
        }
        const void* loc = &r.text;  // ELocString = { wchar_t* }
        std::memcpy(r.bytes.data(), &loc, 4);
    }
    return r.bytes.data();
}

// game thread. True if the box was queued.
bool Show(const char* id) {
    if (!g_cfg.tutorials || !levels::InLevel() || overlay::IsOpen()) return false;
    LoadSeen();
    const int i = Index(id);
    if (i < 0 || g_seen[static_cast<size_t>(i)]) return false;
    if (Now() - g_lastShown < 12.0) return false;  // one at a time
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (game < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(game), 12) || *reinterpret_cast<const int*>(game + 8) != 1) return false;
    const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(game);
    const uintptr_t fn = *reinterpret_cast<const uintptr_t*>(vt + 0x1C);
    if (fn < 0x401000 || fn > 0x800000) return false;
    static char name[48];
    std::snprintf(name, sizeof(name), "ee.hint.%s", id);
    static const char* namePtr = name;
    using Queue_t = void(__thiscall*)(void*, const char**, int, int, float);
    reinterpret_cast<Queue_t>(fn)(reinterpret_cast<void*>(game), &namePtr, 1, 1, 8.0f);
    g_seen[static_cast<size_t>(i)] = true;
    g_lastShown = Now();
    WritePrivateProfileStringA("Tutorials", id, "1", ConfigPath());
    LOG("tutorials: %s shown", id);
    diag::Event("tutorial box %s", id);
    return true;
}

// game thread, every frame in a level
void FeatureTick() {
    size_t n = 0;
    const Feature* f = Features(&n);
    uint32_t now = 0;
    for (size_t i = 0; i < n; ++i)
        if (*f[i].flag) now |= 1u << i;
    if (!g_featureInit) {
        g_featureInit = true;
        const int saved = GetPrivateProfileIntA("Tutorials", "Features", -1, ConfigPath());
        g_featureSeen = saved < 0 ? now : static_cast<uint32_t>(saved);  // first run: nothing is new
    }
    if (now != g_featureSeen) {
        for (size_t i = 0; i < n; ++i)
            if ((now & ~g_featureSeen) >> i & 1) g_featureQueue.push_back(f[i].text());
        g_featureSeen = now;
        char b[16];
        std::snprintf(b, sizeof(b), "%u", static_cast<unsigned>(now));
        WritePrivateProfileStringA("Tutorials", "Features", b, ConfigPath());
    }
    if (g_cfg.tutorials && levels::InLevel()) ContextTick();
    if (g_featureQueue.empty() || !g_cfg.tutorials || !levels::InLevel() || overlay::IsOpen() || Now() - g_lastShown < 9.0) return;
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (game < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(game), 12) || *reinterpret_cast<const int*>(game + 8) != 1) return;
    const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(game);
    const uintptr_t fn = *reinterpret_cast<const uintptr_t*>(vt + 0x1C);
    if (fn < 0x401000 || fn > 0x800000) return;
    SetFeatureText(g_featureQueue.front());
    g_featureQueue.erase(g_featureQueue.begin());
    static const char* namePtr = "ee.hint.feature";
    using Queue_t = void(__thiscall*)(void*, const char**, int, int, float);
    reinterpret_cast<Queue_t>(fn)(reinterpret_cast<void*>(game), &namePtr, 1, 1, 7.0f);
    g_lastShown = Now();
    LOG("tutorials: feature tip shown");
}

// dev.cpp's command file: "tip <ctx id>" or "tip all" queues context tips now (tests their text)
void QueueTest(const char* id) {
    size_t n = 0;
    const Ctx* c = Contexts(&n);
    for (size_t i = 0; i < n; ++i)
        if (!std::strcmp(id, "all") || !std::strcmp(id, c[i].id) || !std::strcmp(id, c[i].id + 4)) g_featureQueue.push_back(c[i].text());
    size_t m = 0;
    const Feature* f = Features(&m);
    if (!std::strcmp(id, "features") || !std::strcmp(id, "all"))
        for (size_t i = 0; i < m; ++i) g_featureQueue.push_back(f[i].text());
    LOG("tutorials: test: %u tip(s) queued", static_cast<unsigned>(g_featureQueue.size()));
}

void ResetSeen() {
    LoadSeen();
    for (size_t i = 0; i < g_seen.size(); ++i) {
        g_seen[i] = false;
        WritePrivateProfileStringA("Tutorials", kTips[i].id, "0", ConfigPath());
    }
    size_t n = 0;
    const Ctx* c = Contexts(&n);
    g_ctxSeen.assign(n, false);
    for (size_t i = 0; i < n; ++i) WritePrivateProfileStringA("Tutorials", c[i].id, "0", ConfigPath());
}

}  // namespace tutorials
