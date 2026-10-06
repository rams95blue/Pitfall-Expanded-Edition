// Character animation: EAnimController::ComputeMatrices (0x61B860) and a runtime explorer.
//
// Layout (PC; from the Xbox debug build's EAnimController::ComputeMatrices 0x397D40 and the PC
// function, which match line for line):
//   EAnimController  +0x04  Matrix44* world matrices, one per skeleton node (64 bytes each)
//                    +0x18  ESkeleton*  (the model's node table)
//                    +0x5A  bool        alternate path (blended/IK nodes)
//   ESkeleton        +0x14  Node*  nodes (0xC0 bytes each)
//                    +0x18  int    node count
//   Node             +0x00  int    parent index (node 0's parent is the root matrix argument)
//                    +0xB4  EString name (char* first)
//   pose scratch     0x917940, 0x30 bytes per node: +0x10 translation, +0x1C flags
//                    (1 = animated this frame, 2 = has rotation), +0x20 rotation
// ComputeMatrices(Matrix44* root): for each node i, world[i] = local(pose[i]) * world[parent].
// Everything drawn for that character afterwards uses these matrices, so this is where
// secondary motion (jiggle bones) can be applied: after the original returns, adjust a node's
// matrix and re-derive its children.
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "addresses.h"
#include "anim.h"

namespace anim {
namespace {

using Compute_t = void(__thiscall*)(void*, void*);
Compute_t g_orig = nullptr;

std::string g_req;
std::set<void*> g_dumped;
DWORD g_dumpUntil = 0;

const char* SafeName(const Node* n) {
    const char* s = n->name;
    if (!s) return "";
    if (IsBadReadPtr(s, 1)) return "<bad>";
    for (int i = 0; i < 64; ++i) {
        if (IsBadReadPtr(s + i, 1)) return "<bad>";
        if (!s[i]) return s;
    }
    return "?";
}

void Dump(Controller* c) {
    const Skeleton* sk = c->skeleton;
    if (!sk || sk->count <= 0 || sk->count > 512) return;
    LOG("anim: controller %p skeleton %p nodes %d flag5A %d", static_cast<void*>(c), static_cast<const void*>(sk), sk->count,
        c->flag5A);
    for (int i = 0; i < sk->count; ++i) {
        const Node& n = sk->nodes[i];
        const float* m = c->world[i].m;
        LOG("anim:   %3d parent %3d %-28s pos %8.2f %8.2f %8.2f", i, i ? n.parent : -1, SafeName(&n), m[12], m[13], m[14]);
    }
}

void __fastcall Compute_Hook(Controller* self, void* /*edx*/, void* root) {
    g_orig(self, root);
    if (g_cfg.debugDumpKey) {
        if (!g_req.empty() && GetFileAttributesA(g_req.c_str()) != INVALID_FILE_ATTRIBUTES) {
            DeleteFileA(g_req.c_str());
            g_dumped.clear();
            g_dumpUntil = GetTickCount() + 200;  // every controller computed in the next 200 ms
        }
        if (g_dumpUntil && GetTickCount() < g_dumpUntil && g_dumped.insert(self).second) Dump(self);
    }
    PostCompute(self, static_cast<const float*>(root));
}

}  // namespace

int FindNode(const Controller* c, const char* name) {
    const Skeleton* sk = c->skeleton;
    if (!sk) return -1;
    for (int i = 0; i < sk->count; ++i)
        if (sk->nodes[i].name && _stricmp(sk->nodes[i].name, name) == 0) return i;
    return -1;
}

void Install() {
    g_orig = reinterpret_cast<Compute_t>(
        patch::Detour(addr::EAnimController_ComputeMatrices, "55 8B EC 83 E4 F0", reinterpret_cast<void*>(&Compute_Hook)));
    if (!g_orig) {
        LOG("anim: ComputeMatrices not hooked");
        return;
    }
    g_req = ConfigPath();
    g_req = g_req.substr(0, g_req.find_last_of("\\/") + 1) + "anim.req";
    LOG("anim: ComputeMatrices hooked");
}

}  // namespace anim
