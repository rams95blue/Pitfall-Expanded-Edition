// "EXPANDED EDITION" page in the game's own book menu (Options), made of the game's own menu items.
//
// The book menus are data: QuickData ui.qdp (resource 891542DA), table UIDDMenuDef (one row per page:
// position, page art, child list {type, row name, platform}, text blurbs) and one table per item
// kind (UIDDTextIconDef buttons, UIDDAdjustableIconDef left/right choices, UIDDSliderIconDef
// sliders). Every lookup goes through FindRow (0x63A8D0, thiscall(project, table, name), ret 8),
// so serving a few extra rows from here adds a page without touching the data file:
//   PauseOptions             the Options page, with "opt.expanded" added after VIDEO
//   opt.expanded             a button (clone of CONTROLS) that opens PauseOptionsExpanded
//   PauseOptionsExpanded     the page (clone of PauseOptionsVideo, blank page art)
//   ee.*                     its items (clones of controls.look / audio.musicvolume)
// The engine does the rest: page flip, cursor, left/right, Back, Undo Changes and Default Values.
//
// Values: items load and save through the save-game variable store, by name ("4<row>AdjustableValue",
// "3<row>SliderValue"; ESaveGameMan Get/SetIntVar 0x65FC80 / 0x65FD40, Get/SetFloatVar 0x65FF30 /
// 0x65FFF0, thiscall(name, value), ret 8). Names starting with "4ee." / "3ee." are answered from
// ptlefix's settings instead, and a change applies at once and is written to ptlefix.ini.
// Each item's "on change" message is set to an id the game does not handle (0xE0+), so cloning
// the look-inversion and music rows does not drag their effects along.
//
// [System] BookMenu=1
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "ssao.h"

namespace audio { void SetMasterVolume(int percent); }
namespace levels { void TestMap(); void RedirectNext(const char*); bool InLevel(); }

namespace bookmenu {
namespace {

struct Table {
    const char* name;
    uint8_t* rows;
    const char** rowNames;
    uint32_t count;
    uint32_t rowSize;
};
struct Child {
    int type;  // 1 menu, 2 text, 3 slider, 4 adjust
    const char* row;
    int platform;  // 0 all, 2 = Xbox/PC
};

using FindRow_t = void*(__thiscall*)(void*, Table*, const char*);
// (the value / default is passed by pointer)
using GetInt_t = int(__thiscall*)(void*, const char*, const int*);
using SetInt_t = void(__thiscall*)(void*, const char*, const int*);
using GetFloat_t = float(__thiscall*)(void*, const char*, const float*);
using SetFloat_t = void(__thiscall*)(void*, const char*, const float*);
FindRow_t oFindRow;
GetInt_t oGetInt;
SetInt_t oSetInt;
GetFloat_t oGetFloat;
SetFloat_t oSetFloat;

// ELocString = { wchar_t* }; the game keeps pointers to these, so they live forever
struct Loc {
    const wchar_t* text;
};

struct Item {
    const char* row;   // "ee.bloom"
    int type;          // 4 adjust, 3 slider
    Loc label;
    std::vector<Loc> options;  // adjust
    int (*get)();
    void (*set)(int);
    float (*getF)();
    void (*setF)(float);
};

void Changed() {
    SaveConfig();
    ssao::Refresh();
}

std::vector<Item>& Items() {
    static std::vector<Item> items = {
        {"ee.ao", 4, {L"SHADOWING"}, {{L"Off"}, {L"Low"}, {L"Medium"}, {L"High"}},
         [] { return g_cfg.ao ? 1 + (g_cfg.aoQuality < 0 ? 0 : g_cfg.aoQuality > 2 ? 2 : g_cfg.aoQuality) : 0; },
         [](int v) {
             g_cfg.ao = v > 0;
             if (v > 0) g_cfg.aoQuality = v - 1;
             Changed();
         }, nullptr, nullptr},
        {"ee.bloom", 4, {L"BLOOM"}, {{L"Off"}, {L"On"}}, [] { return g_cfg.bloom ? 1 : 0; },
         [](int v) { g_cfg.bloom = v != 0, Changed(); }, nullptr, nullptr},
        {"ee.shafts", 4, {L"SUN SHAFTS"}, {{L"Off"}, {L"On"}}, [] { return g_cfg.sunShafts ? 1 : 0; },
         [](int v) { g_cfg.sunShafts = v != 0, Changed(); }, nullptr, nullptr},
        {"ee.grading", 4, {L"COLOR GRADING"}, {{L"Off"}, {L"On"}}, [] { return g_cfg.colorGrading ? 1 : 0; },
         [](int v) { g_cfg.colorGrading = v != 0, Changed(); }, nullptr, nullptr},
        {"ee.sharpen", 4, {L"SHARPENING"}, {{L"Off"}, {L"On"}}, [] { return g_cfg.sharpen ? 1 : 0; },
         [](int v) { g_cfg.sharpen = v != 0, Changed(); }, nullptr, nullptr},
        {"ee.dof", 4, {L"CUTSCENE FOCUS"}, {{L"Off"}, {L"On"}}, [] { return g_cfg.dof ? 1 : 0; },
         [](int v) { g_cfg.dof = v != 0, Changed(); }, nullptr, nullptr},
        {"ee.fps", 4, {L"FPS COUNTER"}, {{L"Off"}, {L"On"}}, [] { return g_cfg.showFps ? 1 : 0; },
         [](int v) { g_cfg.showFps = v != 0, Changed(); }, nullptr, nullptr},
        {"ee.volume", 3, {L"MASTER VOLUME"}, {}, nullptr, nullptr, [] { return g_cfg.masterVolume / 100.0f; },
         [](float v) {
             const int p = static_cast<int>(std::lround(v * 100.0f));
             g_cfg.masterVolume = p < 0 ? 0 : p > 100 ? 100 : p;
             audio::SetMasterVolume(g_cfg.masterVolume);
             SaveConfig();
         }},
    };
    return items;
}

// defaults ("Default Values")
int DefaultIndex(const Item& it) {
    const std::string r = it.row;
    if (r == "ee.ao") return 2;
    if (r == "ee.sharpen" || r == "ee.dof" || r == "ee.fps") return 0;
    return 1;
}

Loc g_menuLabel = {L"EXPANDED EDITION"};
Loc g_testLabel = {L"PLAY TEST MAP"};
const char kTestRow[] = "ee.testmap";
constexpr int kMsgTestMap = 0xF0;  // our button's message (the book's own ids end at 0xA3)
const char kButton[] = "opt.expanded";
const char kPage[] = "PauseOptionsExpanded";

// rows we serve, keyed by name; rebuilt if the template moves (e.g. a language change reloads ui.qdp)
struct Built {
    void* from = nullptr;
    std::vector<uint8_t> row;
};
std::map<std::string, Built> g_rows;
std::vector<uint8_t> g_optionsChildren, g_pageChildren;
std::vector<std::vector<uint8_t>> g_optionLists;
int g_logged = 0;

template <class T>
T& At(std::vector<uint8_t>& row, size_t off) {
    return *reinterpret_cast<T*>(row.data() + off);
}

// a counted array: u32 count, then the elements; returns the element pointer
void* Counted(std::vector<uint8_t>& store, const void* elems, uint32_t n, size_t elemSize) {
    store.assign(4 + n * elemSize, 0);
    std::memcpy(store.data(), &n, 4);
    if (n) std::memcpy(store.data() + 4, elems, n * elemSize);
    return store.data() + 4;
}

void* Serve(void* proj, Table* t, const char* name, const char* templ, void (*edit)(void* proj, Table* t, std::vector<uint8_t>& row)) {
    void* src = oFindRow(proj, t, templ);
    if (!src) {
        if (g_logged++ < 8) LOG("bookmenu: template row %s.%s not found", t->name, templ);
        return nullptr;
    }
    Built& b = g_rows[std::string(t->name) + "/" + name];
    if (b.from != src || b.row.empty()) {
        b.from = src;
        b.row.assign(static_cast<uint8_t*>(src), static_cast<uint8_t*>(src) + t->rowSize);
        edit(proj, t, b.row);
    }
    return b.row.data();
}

void* __fastcall FindRow_H(void* proj, void*, Table* t, const char* name) {
    if (!t || !t->name || !name || !g_cfg.bookMenu) return oFindRow(proj, t, name);
    const char* tn = t->name;

    if (!std::strcmp(tn, "UIDDMenuDef")) {
        if (!std::strcmp(name, "PauseOptions")) {
            void* orig = oFindRow(proj, t, name);
            if (!orig) return orig;
            return Serve(proj, t, name, name, [](void*, Table*, std::vector<uint8_t>& row) {
                // child list +3C: add our button after the last "opt.video"
                const Child* list = At<const Child*>(row, 0x3C);
                const uint32_t n = list ? reinterpret_cast<const uint32_t*>(list)[-1] : 0;
                std::vector<Child> kids(list, list + n);
                size_t at = kids.size();
                for (size_t i = 0; i < kids.size(); ++i)
                    if (kids[i].row && !std::strcmp(kids[i].row, "opt.video")) at = i + 1;
                if (at > kids.size()) at = kids.size();
                kids.insert(kids.begin() + static_cast<long>(at), Child{2, kButton, 0});
                At<void*>(row, 0x3C) = Counted(g_optionsChildren, kids.data(), static_cast<uint32_t>(kids.size()), sizeof(Child));
                LOG("bookmenu: Options page gets EXPANDED EDITION (%u items)", static_cast<unsigned>(kids.size()));
            });
        }
        if (!std::strcmp(name, kPage)) {
            return Serve(proj, t, name, "PauseOptionsVideo", [](void* proj, Table* t, std::vector<uint8_t>& row) {
                std::vector<Child> kids;
                for (const Item& it : Items()) kids.push_back({it.type, it.row, 0});
                kids.push_back({2, kTestRow, 0});
                kids.push_back({2, "video.cancel", 0});
                kids.push_back({2, "video.default", 0});
                At<void*>(row, 0x3C) = Counted(g_pageChildren, kids.data(), static_cast<uint32_t>(kids.size()), sizeof(Child));
                // a blank page (the video page's art has its own heading); PauseTest uses one
                if (const uint8_t* blank = static_cast<const uint8_t*>(oFindRow(proj, t, "PauseTest")))
                    At<const void*>(row, 0x38) = *reinterpret_cast<const void* const*>(blank + 0x38);
                At<void*>(row, 0x44) = nullptr;  // no text blurbs
            });
        }
        return oFindRow(proj, t, name);
    }

    if (!std::strcmp(tn, "UIDDTextIconDef") && !std::strcmp(name, kTestRow)) {
        return Serve(proj, t, name, "opt.controls", [](void*, Table*, std::vector<uint8_t>& row) {
            // right page, above Undo Changes: the cursor moves to the nearest item in the direction
            // pressed, and the settings' cursor position is their value column
            At<float>(row, 0x00) = 0.695f;
            At<float>(row, 0x08) = 0.655f;
            At<uint32_t>(row, 0x0C) = kMsgTestMap;
            At<uint32_t>(row, 0x14) = 0;      // opens no page
            At<const char*>(row, 0x18) = nullptr;
            At<const Loc*>(row, 0x20) = &g_testLabel;
            At<float>(row, 0x2C) = 15.0f;
        });
    }
    if (!std::strcmp(tn, "UIDDTextIconDef") && !std::strcmp(name, kButton)) {
        return Serve(proj, t, name, "opt.controls", [](void*, Table*, std::vector<uint8_t>& row) {
            const float y = At<float>(row, 0x08);
            At<float>(row, 0x08) = y + 0.27f;  // CONTROLS 0.478, AUDIO 0.568, VIDEO 0.658 -> 0.748
            At<const char*>(row, 0x18) = kPage;
            At<const Loc*>(row, 0x20) = &g_menuLabel;
            At<float>(row, 0x2C) = 15.0f;  // font size (CONTROLS uses 17; the name is longer)
        });
    }

    const bool adjust = !std::strcmp(tn, "UIDDAdjustableIconDef"), slider = !std::strcmp(tn, "UIDDSliderIconDef");
    if ((adjust || slider) && !std::strncmp(name, "ee.", 3)) {
        auto& items = Items();
        for (size_t i = 0; i < items.size(); ++i) {
            Item& it = items[i];
            if (std::strcmp(it.row, name)) continue;
            static size_t s_index;
            s_index = i;
            return Serve(proj, t, name, adjust ? "controls.look" : "audio.musicvolume", [](void*, Table* t, std::vector<uint8_t>& row) {
                Item& it = Items()[s_index];
                const float y = 0.17f + 0.06f * static_cast<float>(s_index);
                At<float>(row, 0x2C) = y;                              // label position (x at +24 kept)
                At<uint32_t>(row, 0x20) = 0xE0 + static_cast<uint32_t>(s_index);  // "changed" message: one nobody handles
                At<const Loc*>(row, 0x44) = &it.label;
                if (!std::strcmp(t->name, "UIDDAdjustableIconDef")) {
                    g_optionLists.emplace_back();
                    std::vector<const Loc*> opts;
                    for (const Loc& l : it.options) opts.push_back(&l);
                    At<void*>(row, 0x18) = Counted(g_optionLists.back(), opts.data(), static_cast<uint32_t>(opts.size()), sizeof(void*));
                    At<int>(row, 0x1C) = DefaultIndex(it);
                } else {
                    At<float>(row, 0x24) = 0.167f; // label x as the choices (controls.look)
                    At<float>(row, 0x18) = 1.0f;  // default: full volume
                    At<float>(row, 0x1C) = 0.05f; // step
                }
                At<float>(row, 0x48) = 16.0f;  // font size (the templates use 16..18; our labels are longer)
            });
        }
    }
    return oFindRow(proj, t, name);
}

// ---- the book's message handler (EPauseMain::Message 0x52C590, thiscall(msg, sender, param), ret 0xC):
// our button's message closes the book (0x13, what the pause menu's own "close" command sends) and
// files the level request
using Msg_t = int(__thiscall*)(void*, int, void*, int);
Msg_t oMsg;
void* volatile g_book = nullptr;  // the EPauseMain the last message went to
int __fastcall Msg_H(void* self, void*, int msg, void* sender, int param) {
    g_book = self;
    if (msg == kMsgTestMap) {
        if (levels::InLevel()) {  // pause menu: load it and close the book
            LOG("bookmenu: PLAY TEST MAP (from a level)");
            levels::TestMap();
            return oMsg(self, 0x13, sender, 0);
        }
        LOG("bookmenu: PLAY TEST MAP (front end: new game into the test map)");
        levels::RedirectNext("gym");
        return oMsg(self, 0x7E, sender, 0);  // NEW GAME
    }
    return oMsg(self, msg, sender, param);
}

// ---- values: "4ee.xxxAdjustableValue" / "3ee.xxxSliderValue"
Item* Ours(const char* var, char kind) {
    if (!var || var[0] != kind || std::strncmp(var + 1, "ee.", 3)) return nullptr;
    for (Item& it : Items()) {
        const size_t n = std::strlen(it.row);
        if (!std::strncmp(var + 1, it.row, n) && (var[1 + n] == 'A' || var[1 + n] == 'S')) return &it;
    }
    return nullptr;
}

int __fastcall GetInt_H(void* self, void*, const char* name, const int* def) {
    if (Item* it = Ours(name, '4'))
        if (it->get) return it->get();
    return oGetInt(self, name, def);
}
void __fastcall SetInt_H(void* self, void*, const char* name, const int* pv) {
    if (Item* it = Ours(name, '4')) {
        const int v = pv ? *pv : 0;
        if (it->set && it->get && it->get() != v) it->set(v);
        return;
    }
    oSetInt(self, name, pv);
}
float __fastcall GetFloat_H(void* self, void*, const char* name, const float* def) {
    if (Item* it = Ours(name, '3'))
        if (it->getF) return it->getF();
    return oGetFloat(self, name, def);
}
void __fastcall SetFloat_H(void* self, void*, const char* name, const float* pv) {
    if (Item* it = Ours(name, '3')) {
        const float v = pv ? *pv : 0.0f;
        if (it->setF && it->getF && std::fabs(it->getF() - v) > 1e-4f) it->setF(v);
        return;
    }
    oSetFloat(self, name, pv);
}

}  // namespace

// F1 in the front end (game thread, levels::Tick): the same as the book's button
bool FrontEndNewGame(const char* level) {
    if (!oMsg || !g_book) return false;
    levels::RedirectNext(level);
    oMsg(g_book, 0x7E, nullptr, 0);
    return true;
}

void Install() {
    if (!g_cfg.bookMenu) {
        LOG("bookmenu: off ([System] BookMenu=0)");
        return;
    }
    oFindRow = reinterpret_cast<FindRow_t>(patch::Detour(0x63A8D0, "55 8B EC 83 EC 1C", reinterpret_cast<void*>(&FindRow_H)));
    oGetInt = reinterpret_cast<GetInt_t>(patch::Detour(0x65FC80, "55 8B EC 51 89 4D FC", reinterpret_cast<void*>(&GetInt_H)));
    oSetInt = reinterpret_cast<SetInt_t>(patch::Detour(0x65FD40, "55 8B EC 51 89 4D FC", reinterpret_cast<void*>(&SetInt_H)));
    oGetFloat = reinterpret_cast<GetFloat_t>(patch::Detour(0x65FF30, "55 8B EC 51 89 4D FC", reinterpret_cast<void*>(&GetFloat_H)));
    oSetFloat = reinterpret_cast<SetFloat_t>(patch::Detour(0x65FFF0, "55 8B EC 51 89 4D FC", reinterpret_cast<void*>(&SetFloat_H)));
    oMsg = reinterpret_cast<Msg_t>(patch::Detour(0x52C590, "55 8B EC 81 EC 24 04 00 00", reinterpret_cast<void*>(&Msg_H)));
    const bool ok = oFindRow && oGetInt && oSetInt && oGetFloat && oSetFloat && oMsg;
    LOG("bookmenu: %s", ok ? "EXPANDED EDITION page in the book's Options" : "NOT installed (unknown code)");
}

}  // namespace bookmenu
