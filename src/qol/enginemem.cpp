// The engine's own memory and a level-load hang.
//
// The engine allocates one block at start-up (0x64FDF3: malloc(0x5C00000), 92 MB) and runs its own
// heap in it (manager 0x917848, init 0x6167E0 -> 0x700660; block headers keep the size in 31 bits,
// so the heap can be any size). Every level, its dataset, models, textures and sounds come out of
// that block, and ptlefix's replacements (larger textures from the Wii version and the Xbox
// prototype, the mods\res files copied into each level's dataset) make levels bigger than the
// original budget. After a long session (many levels, a fragmented heap) a big level could no
// longer be loaded: seen once going from Twin Villages to Flooded Monkey Courtyard, a 14 s hang on
// the loading screen and then a crash in the engine's string reader (0x6EB250).
//
// [System] EngineHeapMB (default 192): the size of that block. The process is large-address-aware
// (laa.cpp), so a bigger block costs only address space the game never used.
//
// The string reader itself: EStream >> string (0x6EB250, thiscall(buffer, max), ret 8) reads one
// character at a time until a NUL, but keeps the last character when a read fails, so a stream that
// ran out of data (a resource cut short) made it loop until its counter wrapped round (2^31 reads)
// and wrote far outside the buffer. The replacement stops at the end of the data, logs it, and
// otherwise does exactly what the original does.
//
// enginemem::Log() writes the heap's free space and largest free block to ptlefix.log at each level
// load, to see how close a session comes to the limit.
#include <windows.h>

#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace enginemem {
namespace {

constexpr uintptr_t kHeap = 0x917848;
using Free_t = void(__thiscall*)(void*, uint32_t* total, uint32_t* largest);
const auto HeapFree_ = reinterpret_cast<Free_t>(0x6179B0);
uint32_t g_heapBytes = 0x5C00000;
volatile LONG g_cut = 0;

// EStream >> char*: thiscall(buffer, max) ret 8; the stream's virtual +8 reads n bytes
int __fastcall ReadString(void* stream, void*, char* buf, int max) {
    using Read_t = void(__thiscall*)(void*, void*, int);
    const Read_t read = reinterpret_cast<Read_t>((*reinterpret_cast<void***>(stream))[2]);
    int i = 0;
    char c;
    do {
        c = 0;  // a failed read ends the string (the original kept the last character and looped)
        read(stream, &c, 1);
        if (i < max) buf[i] = c;
        ++i;
        if (c && i > max + (1 << 20)) {  // a megabyte of string: no string in this game is that long
            if (InterlockedIncrement(&g_cut) <= 5) LOG("enginemem: a string in a resource never ended (stream past its data); cut");
            c = 0;
        }
    } while (c);
    if (i > max) {  // too long: cut like the original (at most 80 characters kept)
        const int m = max < 0x50 ? max : 0x50;
        if (m > 0) buf[m - 1] = 0;
    }
    return i;
}

}  // namespace

void Log(const char* when) {
    uint32_t total = 0, largest = 0;
    if (*reinterpret_cast<const uint32_t*>(kHeap + 4) == 0) return;  // not set up yet
    HeapFree_(reinterpret_cast<void*>(kHeap), &total, &largest);
    LOG("enginemem: %s: engine heap %u of %u MB free, largest free block %u MB", when, total >> 20, g_heapBytes >> 20, largest >> 20);
}

void Install() {
    // the heap block's size: the malloc and the heap init each push it
    const int mb = g_cfg.engineHeapMB;
    if (mb > 92 && patch::MatchesHex(0x64FDF3, "68 00 00 C0 05 E8") && patch::MatchesHex(0x64FE0B, "68 00 00 C0 05 8B")) {
        const uint32_t bytes = static_cast<uint32_t>(mb) << 20;
        if (patch::WriteValue<uint32_t>(0x64FDF4, bytes) && patch::WriteValue<uint32_t>(0x64FE0C, bytes)) {
            g_heapBytes = bytes;
            LOG("enginemem: engine heap %d MB (the original 92 MB)", mb);
        }
    }
    if (patch::ReplaceFunction(0x6EB250, "55 8B EC 83 EC 10 89 4D F4 C7 45 F8 00 00 00 00", reinterpret_cast<void*>(&ReadString)))
        LOG("enginemem: string reader stops at the end of a stream");
}

}  // namespace enginemem
