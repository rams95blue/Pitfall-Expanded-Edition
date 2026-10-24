// Mod overlay: files under Game\mods\data\ replace the game's Game\data\ files of the same name.
//
// Every data file the game reads (index.ind, *.arc, Dee/Smo/Geb) is opened through the
// CreateFileA import (IAT 0x869068, 9 call sites). tools/arc/modpack.py builds an overlay (a new index.ind plus
// copies of the changed .arc files with the modded resources appended), so mods never touch the
// original files: delete the mods folder (or [System] Mods=0) to play the original game.
#include <windows.h>

#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/verbose.h"
#include "hisound.h"
#include "modcheck.h"
#include "resmod.h"
#include "../core/modroots.h"

namespace mods {
namespace {

constexpr uintptr_t kIatCreateFileA = 0x869068;
using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
CreateFileA_t oCreateFileA = nullptr;
std::string g_gameDir;  // with trailing backslash
bool g_overlay = false;  // Game\mods\data exists

// the "fmt " chunk of a WAV file (rate, channels, bits); false if unreadable
bool WavFmt(const std::string& path, uint32_t& rate, uint16_t& ch, uint16_t& bits) {
    HANDLE f = oCreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    uint8_t b[256];
    DWORD got = 0;
    ReadFile(f, b, sizeof(b), &got, nullptr);
    CloseHandle(f);
    for (DWORD p = 12; p + 24 <= got;) {
        uint32_t len;
        std::memcpy(&len, b + p + 4, 4);
        if (!std::memcmp(b + p, "fmt ", 4)) {
            std::memcpy(&ch, b + p + 10, 2);
            std::memcpy(&rate, b + p + 12, 4);
            std::memcpy(&bits, b + p + 22, 2);
            return true;
        }
        p += 8 + len + (len & 1);
    }
    return false;
}
bool SameFormat(const std::string& alt, const std::string& orig) {
    uint32_t r1 = 0, r2 = 0;
    uint16_t c1 = 0, c2 = 0, b1 = 0, b2 = 0;
    if (!WavFmt(orig, r2, c2, b2)) return true;  // can't tell: as before
    return WavFmt(alt, r1, c1, b1) && r1 == r2 && c1 == c2 && b1 == b2;
}

HANDLE WINAPI CreateFileA_Hook(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    bool mixerPlays = false;  // a replacement .geb the mixer plays: the original opened below isn't "the game's own" in the Mods tab
    if (g_cfg.debugInputLog && name) LOG("mods: open %s", name);
    if (name && !(access & GENERIC_WRITE)) {
        // find "data\" (or "data/") in the path and look for the same relative path under mods\data
        std::string p(name);
        std::string low(p);
        for (char& c : low) c = static_cast<char>(tolower(static_cast<unsigned char>(c))), c = c == '/' ? '\\' : c;
        size_t i = low.find("data\\");
        if (g_overlay && i != std::string::npos && (i == 0 || low[i - 1] == '\\' || low[i - 1] == '.')) {
            std::string alt = modroots::Find(low.substr(i));  // loose mods\data, then the packs'
            mixerPlays = false;
            // a voice / effect .geb at another rate or channel count than the game's own: the engine
            // would play it at the original's rate and length (wrong pitch, cut short). It keeps the
            // original and the mixer plays the replacement at its own rate (hisound.cpp).
            if (!alt.empty() && low.find("\\geb\\") != std::string::npos && !SameFormat(alt, p)) {
                if (g_cfg.audioMixer && g_cfg.hiresSounds) {
                    verbose::Log("sound", "%s: other rate than the game's, played by the mixer at its own", alt.c_str());
                    // the engine is about to play it: start reading the replacement now
                    const size_t slash = low.find_last_of('\\');
                    const unsigned long h = std::strtoul(low.c_str() + slash + 1, nullptr, 16);
                    if (slash != std::string::npos && h) hisound::Cached(static_cast<uint32_t>(h), true);
                }
                else LOG("mods: %s has another rate than the game's; it needs [Audio] Mixer=1 and HiResSounds=1 (the original plays)", alt.c_str());
                mixerPlays = g_cfg.audioMixer && g_cfg.hiresSounds;  // counted by the mixer, as hi-res
                alt.clear();
            }
            if (!alt.empty()) {
                HANDLE h = oCreateFileA(alt.c_str(), access, share, sa, disp, flags, tmpl);
                if (h != INVALID_HANDLE_VALUE) {
                    LOG("mods: %s -> %s", name, alt.c_str());
                    const bool geb = low.find("\\geb\\") != std::string::npos;
                    modcheck::Used(geb ? modcheck::kVoice : modcheck::kData, low.substr(low.find_last_of('\\') + 1), alt);
                    resmod::OnOpen(name, h);
                    return h;
                }
            }
        }
    }
    HANDLE h = oCreateFileA(name, access, share, sa, disp, flags, tmpl);
    if (h != INVALID_HANDLE_VALUE && name && !(access & GENERIC_WRITE)) {
        resmod::OnOpen(name, h);
        std::string low(name);
        for (char& c : low) c = static_cast<char>(tolower(static_cast<unsigned char>(c))), c = c == '/' ? '\\' : c;
        const size_t g = low.find("\\geb\\");
        if (g != std::string::npos && !mixerPlays) modcheck::Original(modcheck::kVoice, low.substr(g + 5));
    }
    return h;
}

}  // namespace

// call sites of `call [CreateFileA]` (the import table is filled after ptlefix loads, so the call
// sites are redirected instead of the IAT slot)
const uintptr_t kSites[] = {0x5706C6, 0x57189E, 0x678EC1, 0x68C3B9, 0x6CB977, 0x70DE8E, 0x724C3B, 0x724D55, 0x833220};

void Install() {
    if (!g_cfg.mods) return;
    g_gameDir = ConfigPath();
    g_gameDir = g_gameDir.substr(0, g_gameDir.find_last_of("\\/") + 1);
    g_overlay = modroots::AnyDir("data");
    oCreateFileA = &CreateFileA;
    int n = 0;
    for (uintptr_t site : kSites) n += patch::RedirectIndirectCall(site, kIatCreateFileA, reinterpret_cast<void*>(&CreateFileA_Hook));
    LOG("mods: data overlay %s (mods\\data, loose or in a pack), %d/%d file-open sites", g_overlay ? "active" : "absent", n,
        static_cast<int>(sizeof(kSites) / sizeof(kSites[0])));
}

}  // namespace mods
