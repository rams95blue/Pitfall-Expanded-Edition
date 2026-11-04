// probe.exe <Game\> : what the cut objects are and what importing them into 47508760 brings
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <set>
#include <string>

#include "../../../src/core/config.h"
#include "../../../src/studio/archive.h"
#include "../../../src/studio/leveldoc.h"

using namespace studio;
FixConfig g_cfg;
static std::string g_cfgPath;
const char* ConfigPath() { return g_cfgPath.c_str(); }

static void Strings(const Bytes& b) {
    std::string cur;
    for (size_t i = 0; i <= b.size(); ++i) {
        const char c = i < b.size() ? static_cast<char>(b[i]) : 0;
        if (c >= 32 && c < 127) cur += c;
        else {
            if (cur.size() >= 4) std::printf("    str@%zu \"%s\"\n", i - cur.size(), cur.c_str());
            cur.clear();
        }
    }
}

int main(int argc, char** argv) {
    g_cfgPath = std::string(argv[1]) + "ptlefix.ini";
    Archive a;
    a.Open(argv[1]);
    LevelDoc tgt;
    std::string err;
    if (!tgt.Open(a, "#47508760", 0x47508760, false, err)) return std::printf("target: %s\n", err.c_str()), 1;
    std::printf("target %s from %s, %zu objects\n", tgt.name.c_str(), tgt.source.c_str(), tgt.All().size());
    float start[3] = {0, 0, 0};
    for (Ref r : tgt.All())
        if (tgt.groups[r.group].cls == "EIPlayerStart" && tgt.Position(r, start)) {
            std::printf("  start %s at %.1f %.1f %.1f\n", tgt.Get(r)->name.c_str(), start[0], start[1], start[2]);
        }
    struct Want {
        const char* lvl;
        uint32_t h;
        bool proto;
        const char* cls;
    } wants[] = {{"s58b", 0x5511c46c, false, "EIMole"}, {"#9f499b32", 0x9f499b32, false, "EIMole"}, {"#b252ee26", 0xb252ee26, false, "EISavePoint"},
                 {"#ba96749a", 0xba96749a, false, "EICameraFollowTargetOnly"}};
    for (auto& w : wants) {
        LevelDoc s;
        if (!s.Open(a, w.lvl, w.h, w.proto, err)) {
            std::printf("%s: %s\n", w.lvl, err.c_str());
            continue;
        }
        for (Ref r : s.All()) {
            if (s.groups[r.group].cls != w.cls) continue;
            const Record* x = s.Get(r);
            float p[3] = {0, 0, 0};
            s.Position(r, p);
            std::printf("\n%s %s v%d %s: %zu bytes, posOff %d, at %.1f %.1f %.1f\n", w.lvl, w.cls, s.groups[r.group].version, x->name.c_str(), x->data.size(), x->posOff, p[0], p[1], p[2]);
            Strings(x->data);
            for (size_t i = 0; i < x->data.size(); i += 4) {
                float f; std::memcpy(&f, &x->data[i], 4);
                if (i % 32 == 0) std::printf("\n   %3zu:", i);
                std::printf(" %02x%02x%02x%02x(%.3g)", x->data[i], x->data[i+1], i+2<x->data.size()?x->data[i+2]:0, i+3<x->data.size()?x->data[i+3]:0, f);
            }
            std::printf("\n");
            std::string log;
            tgt.Import(s, r, start, log);
            std::printf("  import: %s\n", log.c_str());
        }
    }
    // the proto levels with the two models no story level has
    for (uint32_t lh : {0x3e7ee822u, 0xb8d5ce86u, 0xe411440au}) {
        LevelDoc s;
        if (!s.Open(a, "proto", lh, true, err)) {
            std::printf("proto %08x: %s\n", lh, err.c_str());
            continue;
        }
        for (uint32_t mh : {0x048d0308u, 0xc59d4cbeu}) {
            const leveldata::DsEntry* e = s.ds.Find("Models", mh);
            if (!e) continue;
            std::printf("\nproto %08x has model %08x (%zu bytes)\n", lh, mh, e->data.size());
            Strings(Bytes(e->data.begin(), e->data.begin() + std::min<size_t>(e->data.size(), 400)));
            for (Ref r : s.All()) {
                auto cl = leveldata::Closure(s.ds, s.Get(r)->data, s.hash);
                for (auto& rr : cl)
                    if (rr.ent->hash == mh) std::printf("  used by %s %s\n", s.groups[r.group].cls.c_str(), s.Get(r)->name.c_str());
            }
        }
    }
    return 0;
}
