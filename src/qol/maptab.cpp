// F1 > Maps: the map editor (src/mapcore/editor.cpp) in the game. Saving compiles the map and puts
// it into the game at once (mapedit::ApplyWorld); "Reload" loads it again with Harry kept where he
// stands, so a change is seen in place.
#include <windows.h>

#include <string>

#include "../core/log.h"
#include "../mapcore/editor.h"
#include "../ui/menu.h"
#include "mapedit.h"

namespace levels { void Request(const char* name); bool InLevel(); }
namespace dev { void GoToAfterLoad(const char* map, const float* pos); }

namespace maptab {
namespace {

std::string Loaded() {
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (!mgr || IsBadReadPtr(reinterpret_cast<void*>(mgr + 0x1C), 4)) return "";
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (!lvl || IsBadReadPtr(reinterpret_cast<void*>(lvl + 4), 4)) return "";
    const uintptr_t nm = *reinterpret_cast<const uintptr_t*>(lvl + 4);
    char b[32] = {};
    if (nm && !IsBadReadPtr(reinterpret_cast<void*>(nm), 1)) lstrcpynA(b, reinterpret_cast<const char*>(nm), sizeof(b));
    return b;
}

bool HarryFeet(double* out) {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(h + 0x870), 12)) return false;
    const float* p = reinterpret_cast<const float*>(h + 0x870);
    for (int k = 0; k < 3; ++k) out[k] = p[k];
    return true;
}

mapcore::EditorHost& Host() {
    static mapcore::EditorHost h;
    static bool init = false;
    if (init) return h;
    init = true;
    h.inGame = true;
    h.slots = mapedit::WorldCount();
    h.name = [](int i) { return mapedit::WorldName(i); };
    h.hasFile = [](int i) { return mapedit::HasWorldFile(i); };
    h.load = [](int i, mapcore::Map& m, std::string& err) { return mapedit::WorldSource(i, m, err); };
    h.builtinBox = [](mapcore::Map& m, std::string& err) { return mapedit::BuiltinBox(m, err); };
    h.save = [](int i, const mapcore::Map& m, std::string& msg) {
        const bool ok = mapedit::ApplyWorld(i, m, msg);
        if (ok) msg = "saved and built: " + msg + ". Play it / Reload to see it.";
        return ok;
    };
    h.remove = [](int i, std::string& msg) { return mapedit::DeleteWorld(i, msg); };
    h.status = [](int i) -> std::string {
        if (!mapedit::WorldOn(i)) return mapedit::HasWorldFile(i) ? "not built (see the message above)" : "";
        return std::string("in the game: ") + mapedit::WorldLog(i);
    };
    h.harry = [](double* p) { return levels::InLevel() && HarryFeet(p); };
    h.current = []() {
        const std::string n = Loaded();
        for (int i = 0; i < mapedit::WorldCount(); ++i)
            if (lstrcmpiA(n.c_str(), mapedit::WorldName(i).c_str()) == 0) return i;
        return -1;
    };
    h.play = [](int i, bool keep) {
        const std::string n = mapedit::WorldName(i);
        double p[3];
        if (keep && HarryFeet(p)) {
            const float f[3] = {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]) + 0.5f};
            dev::GoToAfterLoad(n.c_str(), f);
        } else {
            levels::Request(n.c_str());
        }
        LOG("maptab: %s %s", keep ? "reloading" : "loading", n.c_str());
    };
    return h;
}

void Tab() { mapcore::DrawEditor(Host()); }

}  // namespace

void Install() { menu::AddTab("Maps", Tab); }

}  // namespace maptab
