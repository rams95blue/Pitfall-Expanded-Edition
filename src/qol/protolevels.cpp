// Prototype levels: the 70 levels of the November 2003 Xbox prototype, playable in the PC game.
//
// The prototype is the same engine a year earlier, and a level of it loads in the PC game as it
// is: its dataset (every resource the level needs: textures, world model, objects' models,
// scripts) and its level file are in the PC's formats. The launcher's import (Mods > From the Xbox
// prototype > Import its levels) copies them to Game\mods\ports\proto\<level hash>.bin (the
// dataset) and .lvl (the level file, from levels.arc: the prototype's datasets carry no copy of it).
//
// "Load prototype version" puts both in place of the PC level's (resmod::Replace) and loads it; the
// first load of another level puts the PC's back (resmod::Revert). In between the level is the
// prototype's, also when it reloads (dying, the dev reload). Loading it as a level of its own
// under another hash doesn't work: its level description (the PC's, copied) names the level's
// resources by the level's hash in two more places (+8, +0x20: the level file and the world model
// are found by them), and those are the PC level's.
#include "protolevels.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "resmod.h"

namespace levels { void Request(const char* name); }

namespace protolevels {
namespace {

std::vector<uint32_t> g_levels;
volatile uint32_t g_want = 0;  // asked for: the next load of this level is the prototype's
uint32_t g_active = 0;

std::string Dir() {
    std::string d = ConfigPath();
    return d.substr(0, d.find_last_of("\\/") + 1) + "mods\\ports\\proto\\";
}
std::string File(uint32_t h, const char* ext) {
    char b[24];
    std::snprintf(b, sizeof(b), "%08x%s", static_cast<unsigned>(h), ext);
    return Dir() + b;
}
bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool ReadAll(const std::string& p, resmod::Bytes& b) {
    HANDLE h = CreateFileA(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    b.resize(GetFileSize(h, nullptr));
    DWORD got = 0;
    const BOOL ok = b.empty() || ReadFile(h, b.data(), static_cast<DWORD>(b.size()), &got, nullptr);
    CloseHandle(h);
    return ok && got == b.size();
}

void Scan() {
    g_levels.clear();
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((Dir() + "*.bin").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        const std::string n = fd.cFileName;
        if (n.size() != 12 || n.compare(8, 4, ".bin") != 0) continue;
        char* end = nullptr;
        const std::string hex = n.substr(0, 8);
        const uint32_t h = static_cast<uint32_t>(std::strtoul(hex.c_str(), &end, 16));
        if (!end || *end || !Exists(File(h, ".lvl"))) continue;
        g_levels.push_back(h);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    if (!g_levels.empty()) LOG("protolevels: %u levels of the Xbox prototype (Game\\mods\\ports\\proto)", static_cast<unsigned>(g_levels.size()));
}

void PutBack() {
    if (!g_active) return;
    resmod::Revert("Datasets", g_active);
    resmod::Revert("Levels", g_active);
    LOG("protolevels: %08X back to the PC's", static_cast<unsigned>(g_active));
    g_active = 0;
}

}  // namespace

int Count() { return static_cast<int>(g_levels.size()); }
uint32_t Original(int i) { return g_levels[static_cast<size_t>(i)]; }
uint32_t Active() { return g_active; }

void Play(int i) {
    if (i < 0 || i >= Count()) return;
    PlayLevel(g_levels[static_cast<size_t>(i)]);
}
bool PlayLevel(uint32_t orig) {
    bool have = false;
    for (uint32_t h : g_levels) have |= h == orig;
    if (!have) return false;
    g_want = orig;
    char b[16];
    std::snprintf(b, sizeof(b), "#%08x", static_cast<unsigned>(g_want));
    levels::Request(b);
    return true;
}

void BeforeLoad(uint32_t hash) {
    const uint32_t want = g_want;
    if (want && hash == want) {
        g_want = 0;
        if (g_active && g_active != hash) PutBack();
        resmod::Bytes ds, lv;
        // the launcher's level studio saves its edits as <hash>-edit.bin/.lvl: those win
        const bool edit = ReadAll(File(hash, "-edit.bin"), ds) && ReadAll(File(hash, "-edit.lvl"), lv);
        if (edit) LOG("protolevels: %08X: the edited copy (level studio)", static_cast<unsigned>(hash));
        if (!edit && (!ReadAll(File(hash, ".bin"), ds) || !ReadAll(File(hash, ".lvl"), lv))) {
            LOG("protolevels: %08X: files not readable", static_cast<unsigned>(hash));
            return;
        }
        if (!resmod::Replace("Datasets", hash, ds) || !resmod::Replace("Levels", hash, lv)) {
            LOG("protolevels: %08X: not replaced", static_cast<unsigned>(hash));
            return;
        }
        g_active = hash;
        LOG("protolevels: %08X is the Xbox prototype's now (dataset %u bytes, level %u bytes)", static_cast<unsigned>(hash),
            static_cast<unsigned>(ds.size()), static_cast<unsigned>(lv.size()));
        return;
    }
    if (g_active && hash != g_active) PutBack();
}

void Install() { Scan(); }

}  // namespace protolevels
