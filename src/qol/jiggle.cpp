// Secondary motion on character skeletons (work in progress).
//
// Hook point: anim::PostCompute, called after EAnimController::ComputeMatrices has filled the
// per-node world matrices. For now only a debug experiment: [Debug] AnimTestNode=<node name>
// lifts that node by AnimTestOffset units, to confirm the drawn mesh follows these matrices.
#include <windows.h>

#include <cstdlib>
#include <map>
#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../game/anim.h"

namespace jiggle {
std::string g_testNode;
float g_testOffset = 1.0f;
int g_testAxis = 13;
std::map<const void*, int> g_cache;  // skeleton -> node index

void Install() {
    char buf[64];
    GetPrivateProfileStringA("Debug", "AnimTestNode", "", buf, sizeof(buf), ConfigPath());
    g_testNode = buf;
    GetPrivateProfileStringA("Debug", "AnimTestOffset", "1.0", buf, sizeof(buf), ConfigPath());
    g_testOffset = static_cast<float>(atof(buf));
    if (!g_testNode.empty()) LOG("jiggle: test mode, node '%s' offset %.2f", g_testNode.c_str(), g_testOffset);
}

}  // namespace jiggle

namespace anim {
void PostCompute(Controller* c) {
    // debug: re-read the test settings every 2 s so they can be changed while the game runs
    static DWORD next = 0;
    if (g_cfg.debugDumpKey && GetTickCount() >= next) {
        next = GetTickCount() + 2000;
        char buf[64];
        GetPrivateProfileStringA("Debug", "AnimTestNode", "", buf, sizeof(buf), ConfigPath());
        if (jiggle::g_testNode != buf) {
            jiggle::g_testNode = buf;
            jiggle::g_cache.clear();
        }
        GetPrivateProfileStringA("Debug", "AnimTestOffset", "1.0", buf, sizeof(buf), ConfigPath());
        jiggle::g_testOffset = static_cast<float>(atof(buf));
        GetPrivateProfileStringA("Debug", "AnimTestAxis", "13", buf, sizeof(buf), ConfigPath());
        jiggle::g_testAxis = atoi(buf);
    }
    if (jiggle::g_testNode.empty() || !c->skeleton) return;
    auto it = jiggle::g_cache.find(c->skeleton);
    int idx;
    if (it == jiggle::g_cache.end()) {
        idx = FindNode(c, jiggle::g_testNode.c_str());
        jiggle::g_cache[c->skeleton] = idx;
    } else {
        idx = it->second;
    }
    if (idx < 0) return;
    static int logged = 0;
    if (logged < 4) {
        ++logged;
        const float* m = c->world[idx].m;
        LOG("jiggle: test node %d in %p: %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f", idx,
            static_cast<void*>(c), m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
    }
    const int ax = jiggle::g_testAxis;
    if (ax >= 0 && ax < 16) c->world[idx].m[ax] += jiggle::g_testOffset;
}
}  // namespace anim
