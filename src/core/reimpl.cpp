#include "reimpl.h"

#include <cstdio>

#include "log.h"
#include "patch.h"

namespace reimpl {
namespace {
Entry* g_head = nullptr;
}

void Register(Entry* e) {
    e->next = g_head;
    g_head = e;
}

int InstallAll() {
    int n = 0;
    for (Entry* e = g_head; e; e = e->next) {
        if (e->enabled && !e->enabled()) {
            LOG("reimpl: %-40s %08X skipped (disabled)", e->name, static_cast<unsigned>(e->address));
            continue;
        }
        if (patch::ReplaceFunction(e->address, e->prologue, e->function)) {
            LOG("reimpl: %-40s %08X -> ours", e->name, static_cast<unsigned>(e->address));
            ++n;
        } else {
            LOG("reimpl: %-40s %08X FAILED (prologue mismatch?)", e->name, static_cast<unsigned>(e->address));
        }
    }
    return n;
}

void Dump(const char* path) {
    FILE* f = std::fopen(path, "w");
    if (!f) return;
    std::fprintf(f, "address,name\n");
    for (Entry* e = g_head; e; e = e->next) std::fprintf(f, "0x%08X,%s\n", static_cast<unsigned>(e->address), e->name);
    std::fclose(f);
}

}  // namespace reimpl
