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

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/bindings.h"
#include "../input/keys.h"
#include "diag.h"

namespace overlay {
bool IsOpen();
void ShowTip(const char* text, double seconds);
void ShowTipIcon(const char* text, double seconds, const char* icon);
void ShowZone(const char* text, double seconds);
void ShowExit(const char* text, double seconds);
void ShowCaption(const char* text, double seconds);
}  // namespace overlay
namespace cutscenes { bool Active(); }
namespace camfov { bool Letterboxed(); }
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
// a key's name as a tip says it (0.53: mouse buttons in words)
const char* NiceName(uint8_t dik) {
    const char* n = keys::Name(dik);
    if (!std::strcmp(n, "Mouse1")) return "left click";
    if (!std::strcmp(n, "Mouse2")) return "right click";
    if (!std::strcmp(n, "Mouse3")) return "middle mouse";
    return n;
}
std::wstring Key(uint8_t dik) { return W(NiceName(dik)); }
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
        {&g_cfg.grabSteer, [] { return std::wstring(kCenter) + L"Hold " + Key(g_cfg.steerKey) + L" and move the mouse<br>to use Harry's hands (or the arrow keys)."; }},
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
             return std::wstring(kCenter) + L"Item wheel: hold " + Act(18) + L" and press " + dirs + L"<br>(the gas mask too).";
         }},
        {"ctx.quickitems", [](int16_t s, float) { return g_cfg.quickItems && (s == 23 || s == 24); },
         [] { return std::wstring(kCenter) + L"Quick items: " + Key(g_cfg.quickItemKeys[0]) + L" " + Key(g_cfg.quickItemKeys[1]) + L" " +
                     Key(g_cfg.quickItemKeys[2]) + L" " + Key(g_cfg.quickItemKeys[3]) + L" pick an item at once.<br>Hold one to swap that slot's item."; }},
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
         [] { return std::wstring(kCenter) + L"Ice wall: each press of a movement key<br>swings a pick that way."; }},
        {"ctx.icepick", [](int16_t s, float) { return g_cfg.itemMouse && (s == 56 || s == 93) && !MouseFor(5).empty(); },
         [] { return std::wstring(kCenter) + L"Ice picks: hold " + Key(g_cfg.itemMouseKey) + L" and press " + MouseFor(5) +
                     L"<br>to spin them."; }},
        {"ctx.vine", [](int16_t s, float) { return g_cfg.ropeKeys && (s == 57 || s == 73); },
         [] { return std::wstring(kCenter) + (g_cfg.ropeModKey ? L"Hold " + Key(g_cfg.ropeModKey) + L": " : std::wstring()) + Key(g_cfg.ropeUpKey) +
                     L" / " + Key(g_cfg.ropeDownKey) + L" climb the vine." +
                     (g_cfg.grabSteer ? L"<br>Hold " + Key(g_cfg.steerKey) + L" and move the mouse to swing." : L""); }},
        {"ctx.hanging", [](int16_t s, float) { return g_cfg.grabSteer && (s == 21 || s == 13); },
         [] { return std::wstring(kCenter) + L"Hanging: the arrow keys reach and grab,<br>or hold " + Key(g_cfg.steerKey) + L" and move the mouse."; }},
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
         [] { return std::wstring(kCenter) + L"F1: the Expanded Edition settings."; }},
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

// ---- tips as HUD notes ([HUD] TipsInHud, 0.48): the game's markup turned into plain lines with the
// keys as bound. <br> a new line, <prompt cmd=X> the key of that action in brackets, other tags out.
std::string KeyOf(int slot) {
    const bindings::Bind& b = bindings::g_binds[slot];
    return b.primary ? NiceName(b.primary) : "?";
}
// the hands (the right stick: the item direction keys): "arrows" when they are the arrow keys, and
// with the mouse steering on, the other way to do it (0.53)
std::string Hands(const std::string& keysText) {
    const bool arrows = KeyOf(4) == "Up" && KeyOf(5) == "Down" && KeyOf(6) == "Left" && KeyOf(7) == "Right";
    std::string s = "[" + (arrows && keysText == "Up/Down/Left/Right" ? std::string("arrows") : keysText) + "]";
    if (g_cfg.grabSteer && g_cfg.steerTarget == 0 && g_cfg.steerKey) s += " (or hold [" + std::string(NiceName(g_cfg.steerKey)) + "] and move the mouse)";
    return s;
}
std::string PromptKey(std::string cmd) {
    for (char& c : cmd) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    struct M {
        const char* cmd;
        int slot;
    };
    static const M kMap[] = {{"JUMP", 8}, {"SWIM", 8}, {"CROUCH", 9}, {"ROLL", 9}, {"STRIKE", 10}, {"ATTACK", 10}, {"PUNCH", 10},
                             {"HEROIC_SHIFT", 11}, {"RUN", 11}, {"HEROIC", 11}, {"LOOK_AROUND", 12}, {"LOOK", 12}, {"SNEAK", 13},
                             {"TOGGLE_ITEM", 18}, {"ITEM", 18}, {"PAUSE", 16}, {"START", 16}};
    for (const M& m : kMap)
        if (cmd == m.cmd) return "[" + KeyOf(m.slot) + "]";
    const bool left = cmd.find("LEFT") != std::string::npos, right = cmd.find("RIGHT") != std::string::npos;
    const bool lr = cmd.find(" LR") != std::string::npos, ud = cmd.find(" UD") != std::string::npos;
    if (cmd.find("ANALOG") != std::string::npos || cmd.find("STICK") != std::string::npos || cmd.find("DPAD") != std::string::npos) {
        if (left || (!right && cmd.find("DPAD") == std::string::npos)) {  // the movement keys
            if (lr) return "[" + KeyOf(2) + "/" + KeyOf(3) + "]";
            if (ud) return "[" + KeyOf(0) + "/" + KeyOf(1) + "]";
            return "[" + KeyOf(0) + KeyOf(2) + KeyOf(1) + KeyOf(3) + "]";
        }
        if (lr) return Hands(KeyOf(6) + "/" + KeyOf(7));  // the right stick: the item keys
        if (ud) return Hands(KeyOf(4) + "/" + KeyOf(5));
        return Hands(KeyOf(4) + "/" + KeyOf(5) + "/" + KeyOf(6) + "/" + KeyOf(7));
    }
    std::string w = cmd;
    for (char& c : w) c = static_cast<char>(c == '_' ? ' ' : c >= 'A' && c <= 'Z' ? c + 32 : c);
    return "[" + w + "]";
}
std::string PlainTip(const wchar_t* m) {
    std::string out;
    if (!m) return out;
    for (const wchar_t* p = m; *p;) {
        if (*p == L'<') {
            const wchar_t* e = std::wcschr(p, L'>');
            if (!e) break;
            std::wstring tag(p + 1, e);
            std::string t;
            for (wchar_t c : tag) t.push_back(c < 128 ? static_cast<char>(c) : '?');
            std::string lower = t;
            for (char& c : lower) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
            if (lower == "br" || lower == "br/" || lower == "br /") {
                while (!out.empty() && out.back() == ' ') out.pop_back();
                out += '\n';
            } else if (lower.compare(0, 6, "prompt") == 0) {
                size_t at = lower.find("cmd");
                std::string cmd;
                if (at != std::string::npos) {
                    at = t.find('=', at);
                    if (at != std::string::npos) {
                        ++at;
                        while (at < t.size() && t[at] == ' ') ++at;
                        if (at < t.size() && t[at] == '"') {
                            const size_t q = t.find('"', at + 1);
                            cmd = t.substr(at + 1, q == std::string::npos ? std::string::npos : q - at - 1);
                        } else {
                            const size_t sp = t.find_first_of(" /", at);
                            cmd = t.substr(at, sp == std::string::npos ? std::string::npos : sp - at);
                        }
                    }
                }
                if (!out.empty() && out.back() != ' ' && out.back() != '\n') out += ' ';
                out += PromptKey(cmd) + ' ';
            }
            p = e + 1;
            continue;
        }
        const wchar_t c = *p++;
        if (c == L' ' && !out.empty() && (out.back() == ' ' || out.back() == '\n')) continue;
        if (c < 128) out.push_back(static_cast<char>(c));
        else if (c < 0x800) out.push_back(static_cast<char>(0xC0 | (c >> 6))), out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        else out.push_back(static_cast<char>(0xE0 | (c >> 12))), out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F))), out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
    return out;
}

// a tip's text as shown (the variants that follow the settings)
const wchar_t* TipText(int i) {
    if (!std::strcmp(kTips[i].id, "feature")) return FeatureText();
    if (!std::strcmp(kTips[i].id, "bhop") && !g_cfg.bhopAutoHop)  // no hold-to-hop: press each time
        return L"<justify align = center>Jump right as you land to keep your speed!<br>Press<prompt cmd=JUMP>on each landing to keep hopping.";
    if (!std::strcmp(kTips[i].id, "vineclimb")) {  // the button chosen in Gameplay > Vines
        switch (g_cfg.vineClimbButton) {
            case 0x20: return L"<justify align = center>Hold<prompt cmd=HEROIC_SHIFT>and push up or down<br>to climb while swinging!";
            case 0x02: return L"<justify align = center>Hold<prompt cmd=SNEAK>and push up or down<br>to climb while swinging!";
            case 0x01: return L"<justify align = center>Hold<prompt cmd=LOOK_AROUND>and push up or down<br>to climb while swinging!";
            case 0: return L"<justify align = center>Push up or down to climb, even while swinging!";
            default: break;
        }
    }
    return kTips[i].text;
}

// ---- the game's own hint boxes (QueueDialog, EMainGame vf 0x1C, 0x51AF90): with TipsInHud a hint
// row (its +8 kind is the hints' own, "a70 roll hint"'s) becomes a HUD note instead of the box.
// The row is found the way QueueDialog finds it: the DialogStrings table (0x63A720 on EMainGame
// +0x88 with "DialogStrings" 0x888DB8), then FindRow (0x63A8D0, hooked: our ee.hint rows too).
using QueueDialog_t = void(__thiscall*)(void*, const char**, int, int, float);
QueueDialog_t oQueueDialog = nullptr;
const void* DialogRow(void* game, const char* name) {
    if (IsBadReadPtr(static_cast<char*>(game) + 0x88, 4)) return nullptr;
    void* proj = *reinterpret_cast<void**>(static_cast<char*>(game) + 0x88);
    if (!proj) return nullptr;
    using Table_t = void*(__thiscall*)(void*, const char*);
    void* table = reinterpret_cast<Table_t>(0x63A720)(proj, reinterpret_cast<const char*>(0x888DB8));
    if (!table) return nullptr;
    using Find_t = void*(__thiscall*)(void*, void*, const char*);
    return reinterpret_cast<Find_t>(0x63A8D0)(proj, table, name);
}
uint32_t g_hintKind = 0xFFFFFFFF;

// 0.52: the icon a hint shows beside its text: the one its own box shows (<img shader=...>), the
// map-goal move icons swapped for the inventory-style ones the game carries but never shows
// (icon_inv_superrun, _risingstrike, _downsmash), and for hints about an item or a move with no icon
// in their box, that item's or move's
std::string HintIcon(const char* row, const wchar_t* text) {
    std::string icon;
    if (text)
        for (const wchar_t* p = text; *p; ++p) {
            if (p[0] != L'<' || std::towlower(p[1]) != L'i' || std::towlower(p[2]) != L'm' || std::towlower(p[3]) != L'g') continue;
            const wchar_t* s = std::wcsstr(p, L"shader=");
            const wchar_t* gt = std::wcschr(p, L'>');
            if (!s || (gt && s > gt)) continue;
            std::string n;
            for (s += 7; *s && *s != L' ' && *s != L'>' && *s != L'"'; ++s) n.push_back(static_cast<char>(std::tolower(static_cast<int>(*s & 0x7F))));
            if (n.compare(0, 7, "button_") == 0) continue;  // the consoles' buttons
            icon = n;
            break;
        }
    static const char* const kGoal[][2] = {{"icon_map_goal_dash", "icon_inv_superrun"},         {"icon_map_goal_rising_strike", "icon_inv_risingstrike"},
                                           {"icon_map_goal_downsmash", "icon_inv_downsmash"}, {"icon_map_goal_tnt", "icon_inv_tnt"},
                                           {"icon_map_goal_torch", "icon_inv_torch"},         {"icon_map_goal_sling", "icon_inv_sling"},
                                           {"icon_map_goal_shield", "icon_inv_shield"},       {"icon_map_goal_raft", "icon_inv_raft"},
                                           {"icon_map_goal_gasmask", "icon_inv_gasmask"},     {"icon_map_goal_pickaxe", "icon_inv_pickaxe"}};
    for (const auto& g : kGoal)
        if (icon == g[0]) return g[1];
    if (!icon.empty()) return icon;
    static const char* const kRow[][2] = {
        {"Run Hint", "icon_inv_superrun"},
        {"Rising Strike Explain", "icon_inv_risingstrike"}, {"m05 first rising strike hint", "icon_inv_risingstrike"},
        {"m05 rising strike hint", "icon_inv_risingstrike"},
        {"scorpion smash hint", "icon_inv_downsmash"}, {"a202b use strike", "icon_inv_downsmash"}, {"o01RuleEasy", "icon_inv_downsmash"},
        {"Equip Canteen", "icon_inv_canteen"}, {"Equip Canteen and Explain", "icon_inv_canteen"}, {"Refill Canteen", "icon_inv_canteen"},
        {"Refill Canteen and Explain", "icon_inv_canteen"}, {"Healing Font Explain", "icon_inv_canteen"},
        {"tnt aim", "icon_inv_tnt"}, {"tnt throw", "icon_inv_tnt"}, {"tnt toss", "icon_inv_tnt"},
        {"use gasmask", "icon_inv_gasmask"}, {"use icepick climb", "icon_inv_pickaxe"}, {"use raft", "icon_inv_raft"},
        {"sling_reload_prompt", "icon_inv_sling"}};
    for (const auto& r : kRow)
        if (!std::strcmp(row, r[0])) return r[1];
    return std::string();
}
// a new item or move received: the game plays its "jingle" only with the canteen (the row's script
// "sound_jingle", ebe37105); 0.52 plays it with every one of them ([HUD] PickupJingle)
bool Received(const char* row) {
    static const char* const kRows[] = {"Canteen Basics",   "HowToEquip_Sling_Temp", "Raft Explain",      "ice pick lesson",
                                        "tnt lesson",       "receive stink stuff",   "received superdive", "received superrun",
                                        "Rising Strike First Gotten Hint", "bought slam", "bought breakdance", "bought super sling",
                                        "b05 Tiki Challenge", "bought everything",  "bought pitfall"};
    for (const char* r : kRows)
        if (!std::strcmp(row, r)) return true;
    return false;
}
// ESfxManager::PlaySfx (0x4733C0, thiscall(manager [0x90F0C4], sound hash), returns a handle or 0)
// refuses every sound while its "effects held" byte 0x90F0C8 is set (0x4751C0 sets it: a dialog, the
// shop, a cutscene): 0.52 called it right when the hint came, mostly while held, and nothing played. The
// jingle now waits until effects play again (game thread, FeatureTick), at most 15 s.
double g_jingleAt = -1;
void PlayJingle() { g_jingleAt = Now(); }
void JingleTick() {
    if (g_jingleAt < 0) return;
    if (Now() - g_jingleAt > 15.0) {
        g_jingleAt = -1;
        LOG("tutorials: pickup jingle dropped (effects held for 15 s)");
        return;
    }
    static int ok = -1;
    if (ok < 0) ok = patch::MatchesHex(0x4733C0, "55 8B EC 83 EC 0C 89 4D F4") ? 1 : 0;
    void* sfx = *reinterpret_cast<void* const volatile*>(0x90F0C4);
    if (!ok || !sfx || *reinterpret_cast<const volatile uint8_t*>(0x90F0C8)) return;
    g_jingleAt = -1;
    const uint32_t h = reinterpret_cast<uint32_t(__thiscall*)(void*, uint32_t)>(0x4733C0)(sfx, 0x1E86B3CCu);  // "jingle"
    LOG("tutorials: pickup jingle (handle %u)", static_cast<unsigned>(h));
}
// 0.55: hints whose keys the Expanded Edition changed, told with the keys as they are now
std::string K(int slot) { return "[" + KeyOf(slot) + "]"; }
std::string TipOverride(const char* row) {
    const std::string mm = g_cfg.grabSteer && g_cfg.steerKey ? std::string(NiceName(g_cfg.steerKey)) : std::string();
    if (!std::strcmp(row, "use raft"))  // raftwater: input.cpp's Raft
        return "Paddle: " + K(14) + "/" + K(2) + " the left arm, " + K(15) + "/" + K(3) + " the right arm\n(or " + K(0) + "/" + K(1) +
               " and the arrows)" + (mm.empty() ? std::string(".") : ", or hold [" + mm + "] and move the mouse.");
    if (!std::strcmp(row, "use icepick climb"))  // input.cpp's IcePicks
        return "Ice wall: each press of a movement key\nswings a pick that way.";
    if (!std::strcmp(row, "Vine Climb Hint") && g_cfg.ropeKeys)
        return (g_cfg.ropeModKey ? "Hold [" + std::string(NiceName(g_cfg.ropeModKey)) + "]: " : std::string()) + "[" + NiceName(g_cfg.ropeUpKey) +
               "]/[" + NiceName(g_cfg.ropeDownKey) + "] climb up and down vines" + (mm.empty() ? std::string("!") : ",\nhold [" + mm + "] and move the mouse to swing!");
    return std::string();
}
// cinematic text: the game's captions, and any hint queued while a cutscene runs
bool CaptionRow(const char* row) {
    return !std::strcmp(row, "a02b 24hours eariler") || !std::strcmp(row, "to be continued") || !std::strncmp(row, "post credits congrats", 21);
}
bool InCinematic() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    const bool state = h && !IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2) && *reinterpret_cast<const int16_t*>(h + 0x3DC) == 110;
    return state || cutscenes::Active() || camfov::Letterboxed();
}

void __fastcall QueueDialog_H(void* game, void*, const char** name, int a, int b, float seconds) {
    // 0.53: a new item or move keeps the game's own box (the item's picture, the full text, as the original
    // presents it) with the pickup jingle, whatever TipsInHud says ([HUD] ReceivedBox)
    if (g_cfg.receivedBox && name && *name && !IsBadReadPtr(*name, 1) && Received(*name)) {
        if (g_cfg.pickupJingle)
            if (const void* row = DialogRow(game, *name))
                if (*reinterpret_cast<const uint32_t*>(static_cast<const char*>(row) + 4) == 0) PlayJingle();
        LOG("tutorials: \"%s\" in the game's own box", *name);
        oQueueDialog(game, name, a, b, seconds);
        return;
    }
    if (g_cfg.tipsHud && name && *name && !IsBadReadPtr(*name, 1)) {
        if (g_hintKind == 0xFFFFFFFF)
            if (const void* t = DialogRow(game, "a70 roll hint")) g_hintKind = *reinterpret_cast<const uint32_t*>(static_cast<const char*>(t) + 8);
        const void* row = DialogRow(game, *name);
        if (row && g_hintKind != 0xFFFFFFFF && *reinterpret_cast<const uint32_t*>(static_cast<const char*>(row) + 8) == g_hintKind) {
            const wchar_t* const* loc = *reinterpret_cast<const wchar_t* const* const*>(row);
            const wchar_t* text = loc && !IsBadReadPtr(loc, 4) ? *loc : nullptr;
            std::string plain = text && !IsBadReadPtr(text, 2) ? PlainTip(text) : std::string();
            const std::string over = TipOverride(*name);
            if (!over.empty() && !plain.empty()) plain = over;
            if (!plain.empty() && std::strncmp(*name, "name ", 5) == 0) {  // a level's or area's name as you enter it
                overlay::ShowZone(plain.c_str(), g_cfg.zoneSeconds);
                LOG("tutorials: area name \"%s\" at the bottom", *name);
                return;
            }
            if (!plain.empty() && std::strncmp(*name, "enter ", 6) == 0) {  // "To <level>" by an exit
                overlay::ShowExit(plain.c_str(), g_cfg.exitSeconds);
                static std::string lastExit;  // (the game asks for it once per trigger it touches: up to 16 at a time)
                static DWORD lastExitAt = 0;
                if (lastExit != *name || GetTickCount() - lastExitAt > 3000) LOG("tutorials: exit \"%s\" at the bottom", *name);
                lastExit = *name, lastExitAt = GetTickCount();
                return;
            }
            if (!plain.empty() && (CaptionRow(*name) || InCinematic())) {
                const double sec = g_cfg.captionSeconds > 0 ? g_cfg.captionSeconds : seconds > 0 ? seconds : 4.0;
                overlay::ShowCaption(plain.c_str(), sec);
                LOG("tutorials: cinematic text \"%s\" at the bottom", *name);
                return;
            }
            if (!plain.empty()) {
                const double sec = g_cfg.gameTipSeconds > 0 ? g_cfg.gameTipSeconds : seconds > 0 ? seconds : 7.0;
                const std::string icon = HintIcon(*name, text);
                overlay::ShowTipIcon(plain.c_str(), sec, icon.empty() ? nullptr : icon.c_str());
                const uint32_t script = *reinterpret_cast<const uint32_t*>(static_cast<const char*>(row) + 4);
                if (g_cfg.pickupJingle && (Received(*name) || script == 0xEBE37105u)) PlayJingle();
                LOG("tutorials: hint \"%s\" in the HUD%s%s", *name, icon.empty() ? "" : " with ", icon.c_str());
                return;
            }
        }
    }
    // the game's own box: the jingle for the items and moves it has none for
    if (g_cfg.pickupJingle && !g_cfg.tipsHud && !g_cfg.receivedBox && name && *name && !IsBadReadPtr(*name, 1) && Received(*name))
        if (const void* row = DialogRow(game, *name))
            if (*reinterpret_cast<const uint32_t*>(static_cast<const char*>(row) + 4) == 0) PlayJingle();
    oQueueDialog(game, name, a, b, seconds);
}

}  // namespace

void Install() {
    oQueueDialog = reinterpret_cast<QueueDialog_t>(patch::Detour(0x51AF90, "55 8B EC 6A FF", reinterpret_cast<void*>(&QueueDialog_H)));
    LOG("tutorials: hint boxes %s", oQueueDialog ? "hooked (TipsInHud: as HUD notes)" : "NOT hooked");
}

// bookmenu.cpp's FindRow hook: "ee.hint.<id>" in DialogStrings. `templ` is the row of a game hint.
void* ServeRow(const char* name, const void* templ, uint32_t rowSize) {
    if (std::strncmp(name, "ee.hint.", 8) || !templ) return nullptr;
    const int i = Index(name + 8);
    if (i < 0) return nullptr;
    Row& r = Rows()[static_cast<size_t>(i)];
    if (r.from != templ || r.bytes.size() != rowSize) {
        r.from = const_cast<void*>(templ);
        r.bytes.assign(static_cast<const uint8_t*>(templ), static_cast<const uint8_t*>(templ) + rowSize);
        r.text = TipText(i);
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
    if (g_cfg.tipsHud) {  // a HUD note in the journal hand ([HUD] TipsInHud)
        overlay::ShowTip(PlainTip(TipText(i)).c_str(), g_cfg.tipSeconds);
        g_seen[static_cast<size_t>(i)] = true;
        g_lastShown = Now();
        WritePrivateProfileStringA("Tutorials", id, "1", ConfigPath());
        LOG("tutorials: %s shown in the HUD", id);
        return true;
    }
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
void HintTestTick();
void FeatureTick() {
    JingleTick();
    HintTestTick();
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
    const double gap = g_cfg.tipsHud ? g_cfg.tipSeconds + 0.5 : 9.0;
    if (g_featureQueue.empty() || !g_cfg.tutorials || !levels::InLevel() || overlay::IsOpen() || Now() - g_lastShown < gap) return;
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (game < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(game), 12) || *reinterpret_cast<const int*>(game + 8) != 1) return;
    if (g_cfg.tipsHud) {
        overlay::ShowTip(PlainTip(g_featureQueue.front().c_str()).c_str(), g_cfg.tipSeconds);
        g_featureQueue.erase(g_featureQueue.begin());
        g_lastShown = Now();
        LOG("tutorials: feature tip shown in the HUD");
        return;
    }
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

// ---- testing (F1 > Developer): every row of the game's DialogStrings table, and one queued as a script
// would (game thread, FeatureTick)
std::vector<std::string> DialogRowNames() {
    std::vector<std::string> out;
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (game < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(game + 0x88), 4)) return out;
    void* proj = *reinterpret_cast<void**>(game + 0x88);
    if (!proj) return out;
    using Table_t = void*(__thiscall*)(void*, const char*);
    const uint8_t* table = static_cast<const uint8_t*>(reinterpret_cast<Table_t>(0x63A720)(proj, reinterpret_cast<const char*>(0x888DB8)));
    if (!table || IsBadReadPtr(table, 0x14)) return out;
    const char* const* names = *reinterpret_cast<const char* const* const*>(table + 8);
    const uint32_t n = *reinterpret_cast<const uint32_t*>(table + 0xC);
    if (!names || n > 4096 || IsBadReadPtr(names, n * 4)) return out;
    for (uint32_t i = 0; i < n; ++i)
        if (names[i] && !IsBadReadPtr(names[i], 1)) out.emplace_back(names[i]);
    return out;
}
std::string g_hintTest;
void QueueHint(const char* row) { g_hintTest = row ? row : ""; }
void HintTestTick() {
    if (g_hintTest.empty()) return;
    static std::string keep;
    keep = g_hintTest;
    g_hintTest.clear();
    static const char* p = nullptr;
    p = keep.c_str();
    const uintptr_t game = *reinterpret_cast<const volatile uintptr_t*>(0x910580);
    if (game < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(game), 4)) return;
    const uintptr_t fn = *reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const uintptr_t*>(game) + 0x1C);
    reinterpret_cast<void(__thiscall*)(void*, const char**, int, int, float)>(fn)(reinterpret_cast<void*>(game), &p, 1, 1, 6.0f);
    LOG("tutorials: test: hint \"%s\" queued", keep.c_str());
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
