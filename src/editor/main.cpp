// PTLE Map Editor.exe: the window around the editor. Menus, toolbar, the four views, the side panel
// and the status bar; files (open, save, save as, the game's map slots, recent files); and what keeps
// work safe: saves written whole or not at all with the last version kept as .bak, autosaves every
// few minutes, a session lock that offers the autosaves after a crash, an emergency save when the
// editor itself crashes, a prompt before unsaved work is dropped, and a watch on the file for changes
// made by another program (TrenchBroom, a text editor).
#include <windows.h>
#include <commdlg.h>
#include <d3d9.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <string>
#include <vector>

#include "../mapcore/compile.h"
#include "../qol/debugbox_data.h"
#include "../ui/theme.h"
#include "app.h"
#include "backdrop.h"
#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace editor {

App g_app;
void ApplyClip();
void Look3DAt(Vec3 lo, Vec3 hi);
void CmdBuild();
void CmdBuildInto();

namespace {

const char* kGameExe = "PITFALL The Lost Expedition.exe";
HWND g_hwnd = nullptr;
IDirect3D9* g_d3d = nullptr;
IDirect3DDevice9* g_dev = nullptr;
D3DPRESENT_PARAMETERS g_pp = {};
bool g_resetPending = false, g_quit = false;
UINT g_newW = 0, g_newH = 0;
float g_scale = 1.0f;
std::string g_dataDir;  // autosaves, log, settings: Game\mods\editor\ (or next to the exe)
std::string g_ini, g_logPath;
FILE* g_log = nullptr;

// ---------------------------------------------------------------- small helpers
bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
std::string Dir(const std::string& p) {
    const size_t s = p.find_last_of("\\/");
    return s == std::string::npos ? std::string() : p.substr(0, s + 1);
}
std::string BaseName(const std::string& p) {
    const size_t s = p.find_last_of("\\/");
    std::string b = s == std::string::npos ? p : p.substr(s + 1);
    const size_t d = b.find_last_of('.');
    return d == std::string::npos ? b : b.substr(0, d);
}
double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}
FILETIME WriteTime(const std::string& p) {
    FILETIME ft = {};
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExA(p.c_str(), GetFileExInfoStandard, &a)) ft = a.ftLastWriteTime;
    return ft;
}
bool SameTime(FILETIME a, FILETIME b) { return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime; }
std::string MapsDir() { return g_app.gameDir.empty() ? g_app.selfDir : g_app.gameDir + "mods\\maps\\"; }
std::string SlotName(int i) {
    if (i == 8) return "box";
    char b[8];
    std::snprintf(b, sizeof(b), "u%02d", i + 1);
    return b;
}
std::string SlotPath(int i) { return g_app.gameDir + "mods\\maps\\" + SlotName(i) + ".map"; }

void FindGame() {
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    g_app.selfDir = Dir(self);
    std::vector<std::string> cands = {g_app.selfDir, g_app.selfDir + "Game\\", g_app.selfDir + "..\\"};
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Software\\Aspyr Media\\PITFALL The Lost Expedition\\Install", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        char path[MAX_PATH] = {};
        DWORD size = sizeof(path) - 1, type = 0;
        if (RegQueryValueExA(k, "path", nullptr, &type, reinterpret_cast<BYTE*>(path), &size) == ERROR_SUCCESS && path[0]) {
            std::string p = path;
            if (p.back() != '\\') p += '\\';
            cands.push_back(p + "Game\\");
        }
        RegCloseKey(k);
    }
    for (const std::string& c : cands)
        if (Exists(c + kGameExe)) {
            g_app.gameDir = c;
            break;
        }
}

// ---------------------------------------------------------------- settings
void LoadSettings() {
    Settings& s = g_app.set;
    auto I = [](const char* k, int d) { return static_cast<int>(GetPrivateProfileIntA("Editor", k, d, g_ini.c_str())); };
    auto S = [](const char* k, const std::string& d) {
        char b[512];
        GetPrivateProfileStringA("Editor", k, d.c_str(), b, sizeof(b), g_ini.c_str());
        return std::string(b);
    };
    s.gridIdx = std::max(0, std::min(kGridCount - 1, I("Grid", s.gridIdx)));
    s.snap = I("Snap", 1) != 0;
    s.autosaveMin = std::max(0, I("AutosaveMinutes", s.autosaveMin));
    s.cylinderSides = std::max(3, std::min(32, I("CylinderSides", s.cylinderSides)));
    s.stairStep = std::max(1, std::min(256, I("StairStep", s.stairStep)));
    s.archSegments = std::max(2, std::min(24, I("ArchPieces", s.archSegments)));
    s.archThick = std::max(1, I("ArchThickness", static_cast<int>(s.archThick)));
    s.material = S("Material", s.material);
    s.topMaterial = S("TopMaterial", s.topMaterial);
    s.entityClass = S("EntityClass", s.entityClass);
    s.sidebar = static_cast<float>(I("Sidebar", static_cast<int>(s.sidebar)));
    s.wire3d = I("Wireframe3D", 0) != 0;
    s.tex3d = I("Textures3D", 1) != 0;
    s.recent.clear();
    for (int i = 0; i < 8; ++i) {
        char k[16];
        std::snprintf(k, sizeof(k), "Recent%d", i);
        const std::string r = S(k, "");
        if (!r.empty()) s.recent.push_back(r);
    }
}
void SaveSettings() {
    const Settings& s = g_app.set;
    auto PI = [](const char* k, int v) {
        char b[16];
        std::snprintf(b, sizeof(b), "%d", v);
        WritePrivateProfileStringA("Editor", k, b, g_ini.c_str());
    };
    auto PS = [](const char* k, const std::string& v) { WritePrivateProfileStringA("Editor", k, v.c_str(), g_ini.c_str()); };
    PI("Grid", s.gridIdx);
    PI("Snap", s.snap ? 1 : 0);
    PI("AutosaveMinutes", s.autosaveMin);
    PI("CylinderSides", s.cylinderSides);
    PI("StairStep", s.stairStep);
    PI("ArchPieces", s.archSegments);
    PI("ArchThickness", static_cast<int>(s.archThick));
    PS("Material", s.material);
    PS("TopMaterial", s.topMaterial);
    PS("EntityClass", s.entityClass);
    PI("Sidebar", static_cast<int>(s.sidebar));
    PI("Wireframe3D", s.wire3d ? 1 : 0);
    PI("Textures3D", s.tex3d ? 1 : 0);
    for (int i = 0; i < 8; ++i) {
        char k[16];
        std::snprintf(k, sizeof(k), "Recent%d", i);
        PS(k, i < static_cast<int>(s.recent.size()) ? s.recent[static_cast<size_t>(i)] : "");
    }
}
void AddRecent(const std::string& p) {
    auto& r = g_app.set.recent;
    r.erase(std::remove(r.begin(), r.end(), p), r.end());
    r.insert(r.begin(), p);
    if (r.size() > 8) r.resize(8);
    SaveSettings();
}

// ---------------------------------------------------------------- files
FILETIME g_fileTime = {};      // the open file's time when we last read or wrote it
bool g_changedOnDisk = false;  // another program wrote it
double g_lastAutosave = 0;
int g_autosaveSlot = 0;

std::string Title() {
    std::string t = g_app.doc.path.empty() ? "untitled" : g_app.doc.path;
    if (g_app.doc.dirty) t += " *";
    return t + " - PTLE Map Editor " PTLEFIX_VERSION;
}

bool OpenFile(const std::string& path) {
    std::string msg;
    std::vector<std::string> warn;
    try {
        if (!g_app.doc.Open(path, msg, &warn)) {
            Say("can't open " + path + ": " + msg);
            return false;
        }
    } catch (const std::exception& e) {
        Say(std::string("can't open: ") + e.what());
        return false;
    }
    g_app.openWarnings = warn;
    {
        // the game level the map was built over comes back with it
        const Entity* w = g_app.doc.map.Find("worldspawn");
        const char* bd = w ? w->Get("ptle_backdrop") : nullptr;
        std::string m;
        if (bd && *bd && !g_app.gameDir.empty()) {
            if (!(g_backdrop.loaded && g_backdrop.name == bd) && !LoadBackdropByName(g_app.gameDir, bd, m)) Log("%s", m.c_str());
        } else if (g_backdrop.loaded) {
            ClearBackdrop();
        }
    }
    g_fileTime = WriteTime(path);
    g_changedOnDisk = false;
    AddRecent(path);
    FrameAll();
    RunCheck();
    char b[200];
    std::snprintf(b, sizeof(b), "opened %s%s", path.c_str(), warn.empty() ? "" : " (some broken brushes were left out: see Problems)");
    Say(b);
    return true;
}

bool SaveFile(const std::string& path) {
    // the version on disk is kept as <file>.bak first
    if (Exists(path)) CopyFileA(path.c_str(), (path + ".bak").c_str(), FALSE);
    std::string msg;
    CreateDirectoryA(Dir(path).c_str(), nullptr);
    if (!g_app.doc.SaveTo(path, msg)) {
        Say("NOT saved: " + msg);
        MessageBoxA(g_hwnd, ("The map was not saved:\n" + msg + "\n\nYour work is still open here.").c_str(), "PTLE Map Editor", MB_ICONERROR);
        return false;
    }
    g_fileTime = WriteTime(path);
    g_changedOnDisk = false;
    AddRecent(path);
    Say("saved " + path);
    return true;
}

std::string FileDialog(bool save, const std::string& start) {
    char file[MAX_PATH] = "";
    if (!start.empty()) lstrcpynA(file, start.c_str(), MAX_PATH);
    const std::string dir = MapsDir();
    OPENFILENAMEA o = {};
    o.lStructSize = sizeof(o);
    o.hwndOwner = g_hwnd;
    o.lpstrFilter = "Brush maps (*.map)\0*.map\0All files\0*.*\0";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.lpstrInitialDir = dir.c_str();
    o.lpstrDefExt = "map";
    o.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const BOOL ok = save ? GetSaveFileNameA(&o) : GetOpenFileNameA(&o);
    return ok ? std::string(file) : std::string();
}

bool Save() {
    if (g_app.doc.path.empty()) {
        const std::string p = FileDialog(true, "");
        if (p.empty()) return false;
        return SaveFile(p);
    }
    return SaveFile(g_app.doc.path);
}

// autosave: <data>\autosave\<name>.<n>.map, five kept in turn
void Autosave(bool force) {
    if (!g_app.doc.dirty) return;
    if (!force && (g_app.set.autosaveMin <= 0 || Now() - g_lastAutosave < g_app.set.autosaveMin * 60.0)) return;
    g_lastAutosave = Now();
    const std::string dir = g_dataDir + "autosave\\";
    CreateDirectoryA(dir.c_str(), nullptr);
    char name[64];
    std::snprintf(name, sizeof(name), ".%d.map", g_autosaveSlot);
    g_autosaveSlot = (g_autosaveSlot + 1) % 5;
    const std::string p = dir + (g_app.doc.path.empty() ? std::string("untitled") : BaseName(g_app.doc.path)) + name;
    std::string err;
    if (mapcore::WriteTextAtomic(p, mapcore::Write(g_app.doc.map), err)) {
        Log("autosaved to %s", p.c_str());
        if (!force) Say("autosaved");
    } else {
        Log("autosave failed: %s", err.c_str());
    }
}

// ---------------------------------------------------------------- crash safety
std::string g_lock;
LONG WINAPI Crashed(EXCEPTION_POINTERS* ep) {
    static volatile LONG once = 0;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_EXECUTE_HANDLER;
    char path[MAX_PATH];
    std::snprintf(path, sizeof(path), "%scrash-%ld.map", g_dataDir.c_str(), static_cast<long>(std::time(nullptr)));
    bool saved = false;
    try {
        std::string err;
        saved = mapcore::WriteTextAtomic(path, mapcore::Write(g_app.doc.map), err);
    } catch (...) {
    }
    Log("CRASH: exception %08lX at %p; the map %s %s", ep ? ep->ExceptionRecord->ExceptionCode : 0UL, ep ? ep->ExceptionRecord->ExceptionAddress : nullptr,
        saved ? "was saved to" : "could NOT be saved to", path);
    if (g_log) fflush(g_log);
    char msg[700];
    std::snprintf(msg, sizeof(msg),
                  "The map editor ran into an error and has to close.\n\n%s\n%s\n\nThe log is %s.",
                  saved ? "Your map was saved to:" : "Your map could not be saved; the last autosave is in:", saved ? path : (g_dataDir + "autosave").c_str(),
                  g_logPath.c_str());
    MessageBoxA(nullptr, msg, "PTLE Map Editor", MB_ICONERROR);
    return EXCEPTION_EXECUTE_HANDLER;
}

// the previous session ended without closing: its autosaves (newest first)
std::vector<std::pair<std::string, FILETIME>> g_recovery;
void CheckRecovery() {
    g_lock = g_dataDir + "session.lock";
    if (Exists(g_lock)) {
        WIN32_FIND_DATAA fd;
        const std::string pat = g_dataDir + "autosave\\*.map";
        HANDLE h = FindFirstFileA(pat.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do g_recovery.push_back({g_dataDir + "autosave\\" + fd.cFileName, fd.ftLastWriteTime});
            while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        const std::string pat2 = g_dataDir + "crash-*.map";
        h = FindFirstFileA(pat2.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do g_recovery.push_back({g_dataDir + fd.cFileName, fd.ftLastWriteTime});
            while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        std::sort(g_recovery.begin(), g_recovery.end(), [](const auto& a, const auto& b) { return CompareFileTime(&a.second, &b.second) > 0; });
        if (g_recovery.size() > 8) g_recovery.resize(8);
        Log("the last session did not close normally: %zu autosave(s) offered", g_recovery.size());
    }
    if (FILE* f = std::fopen(g_lock.c_str(), "wb")) {
        std::fprintf(f, "%lu\n", GetCurrentProcessId());
        std::fclose(f);
    }
}

// ---------------------------------------------------------------- pending actions behind "unsaved changes?"
enum class Act { None, New, NewEmpty, NewPond, Open, OpenPath, OpenSlot, Exit };
bool g_levelsOpen = false;  // the Game levels window
int g_levelLoad = -1;       // a level to load (next frame of the window)
bool g_levelNew = false;    // ... into a new map
bool g_keysOpen = false;    // Help > Keys and mouse
bool g_xformOpen = false;   // the Transform dialog
// a slot with no file of its own: the box's built-in source, or a new room that saves into the slot
void OpenSlot(const std::string& path) {
    Map m;
    std::string err;
    const bool box = BaseName(path) == "box";  // (BaseName drops the extension: "box.map" never matched, 0.39-0.47)
    if (box) {
        if (!mapcore::Parse(debugbox::kMap, m, err)) {
            Say("the built-in box does not parse: " + err);
            return;
        }
    } else {
        m = EmptyRoom();
    }
    if (g_backdrop.loaded) ClearBackdrop();
    g_app.doc.New(m);
    g_app.doc.path = path;
    g_app.doc.dirty = true;
    g_fileTime = {};
    FrameAll();
    Say(box ? "the debug box's built-in map: saving writes " + path : "a new room for " + BaseName(path) + ": saving writes it");
}
Act g_pending = Act::None;
std::string g_pendingPath;
void Do(Act a, const std::string& path) {
    switch (a) {
        case Act::New:
            if (g_backdrop.loaded) ClearBackdrop();
            g_app.doc.New(EmptyRoom());
            g_fileTime = {};
            FrameAll();
            Say("a new map: an empty room");
            break;
        case Act::NewPond:
            if (g_backdrop.loaded) ClearBackdrop();
            g_app.doc.New(PondRoom());
            g_fileTime = {};
            FrameAll();
            Say("a new map: a room with a pond (F9 runs it in the game)");
            break;
        case Act::NewEmpty: {
            if (g_backdrop.loaded) ClearBackdrop();
            Map m;
            m.World();
            g_app.doc.New(m);
            g_fileTime = {};
            FrameAll();
            Say("a new, empty map");
            break;
        }
        case Act::Open: {
            const std::string p = FileDialog(false, "");
            if (!p.empty()) OpenFile(p);
            break;
        }
        case Act::OpenPath: OpenFile(path); break;
        case Act::OpenSlot: OpenSlot(path); break;
        case Act::Exit: g_quit = true; break;
        default: break;
    }
}
void Ask(Act a, const std::string& path = "") {
    if (!g_app.doc.dirty) {
        Do(a, path);
        return;
    }
    g_pending = a;
    g_pendingPath = path;
}

// ---------------------------------------------------------------- run in the game
int g_runSlot = 0;
bool g_runOpen = false;
void RunInGame(int slot) {
    if (g_app.gameDir.empty()) {
        Say("the game was not found next to the editor: put the editor in the game's folder");
        return;
    }
    mapcore::Model md;
    std::string err;
    if (!mapcore::CompileModel(g_app.doc.map, SlotName(slot).c_str(), mapcore::Options(), md, err)) {
        Say("not run: it does not build (" + err + ")");
        g_app.buildLog = "Build failed: " + err;
        return;
    }
    const std::string p = SlotPath(slot);
    CreateDirectoryA((g_app.gameDir + "mods").c_str(), nullptr);
    CreateDirectoryA((g_app.gameDir + "mods\\maps").c_str(), nullptr);
    if (Exists(p)) CopyFileA(p.c_str(), (p + ".bak").c_str(), FALSE);
    if (!mapcore::Save(p, g_app.doc.map, err)) {
        Say("not run: " + err);
        return;
    }
    if (g_app.doc.path.empty() || _stricmp(g_app.doc.path.c_str(), p.c_str()) == 0) {
        g_app.doc.path = p, g_app.doc.dirty = false;
        g_fileTime = WriteTime(p);
    }
    WritePrivateProfileStringA("Debug", "BootOnce", SlotName(slot).c_str(), (g_app.gameDir + "ptlefix.ini").c_str());
    const std::string exe = g_app.gameDir + kGameExe;
    std::string cmd = "\"" + exe + "\"";
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessA(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, g_app.gameDir.c_str(), &si, &pi)) {
        Say("the game did not start (error " + std::to_string(GetLastError()) + ")");
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Say("the game starts in " + SlotName(slot) + " (it builds the map as it starts)");
}

// ---------------------------------------------------------------- UI
void ToolButton(const char* label, Tool t, const char* tip) {
    const bool on = g_app.tool == t;
    if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::Button(label)) g_app.tool = t;
    if (on) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    ImGui::SameLine();
}

void MenuBar() {
    Doc& doc = g_app.doc;
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New (an empty room)", "Ctrl+N")) Ask(Act::New);
        if (ImGui::MenuItem("New (nothing)")) Ask(Act::NewEmpty);
        if (ImGui::MenuItem("New (a room with a pond of water)")) Ask(Act::NewPond);
        if (ImGui::MenuItem("Open...", "Ctrl+O")) Ask(Act::Open);
        if (ImGui::BeginMenu("Open a game map slot", !g_app.gameDir.empty())) {
            for (int i = 0; i < 9; ++i) {
                const std::string p = SlotPath(i);
                const std::string lab = SlotName(i) + (i == 8 ? "  (the debug box)" : "") + (Exists(p) ? "" : i == 8 ? "  (built in)" : "  (empty: a new room)");
                if (ImGui::MenuItem(lab.c_str())) Ask(Exists(p) ? Act::OpenPath : Act::OpenSlot, p);
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Game levels (build over one)...", "Ctrl+Shift+L", false, !g_app.gameDir.empty())) g_levelsOpen = true;
        if (ImGui::MenuItem("Game objects (every object of the game)...", "Ctrl+Shift+O", false, !g_app.gameDir.empty())) g_objectsOpen = true;
        if (ImGui::BeginMenu("Recent", !g_app.set.recent.empty())) {
            for (const std::string& r : g_app.set.recent)
                if (ImGui::MenuItem(r.c_str())) Ask(Act::OpenPath, r);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S")) Save();
        if (ImGui::MenuItem("Save as...", "Ctrl+Shift+S")) {
            const std::string p = FileDialog(true, doc.path);
            if (!p.empty()) SaveFile(p);
        }
        if (ImGui::MenuItem("Revert to the saved file", nullptr, false, !doc.path.empty())) Ask(Act::OpenPath, doc.path);
        if (ImGui::MenuItem("Autosave now")) Autosave(true), Say("autosaved");
        if (ImGui::MenuItem("Open the autosave folder")) ShellExecuteA(nullptr, "open", (g_dataDir + "autosave").c_str(), nullptr, nullptr, SW_SHOW);
        ImGui::Separator();
        if (ImGui::MenuItem("Exit")) Ask(Act::Exit);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        const std::string u = doc.UndoLabel(), r = doc.RedoLabel();
        if (ImGui::MenuItem(("Undo " + u).c_str(), "Ctrl+Z", false, !u.empty())) doc.Undo();
        if (ImGui::MenuItem(("Redo " + r).c_str(), "Ctrl+Y", false, !r.empty())) doc.Redo();
        ImGui::Separator();
        const bool sel = doc.HasSelection();
        if (ImGui::MenuItem("Cut", "Ctrl+X", false, sel)) CmdCopy(true);
        if (ImGui::MenuItem("Copy", "Ctrl+C", false, sel)) CmdCopy(false);
        if (ImGui::MenuItem("Paste", "Ctrl+V")) CmdPaste(false);
        if (ImGui::MenuItem("Paste in place", "Ctrl+Shift+V")) CmdPaste(true);
        if (ImGui::MenuItem("Delete", "Del", false, sel)) CmdDelete();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, sel)) CmdDuplicate();
        ImGui::Separator();
        if (ImGui::MenuItem("Select all", "Ctrl+A")) doc.SelectAll();
        if (ImGui::MenuItem("Select none", "Esc")) doc.ClearSelection();
        if (ImGui::MenuItem("Invert the selection")) doc.InvertSelection();
        if (ImGui::MenuItem(("Select brushes with " + g_app.set.material).c_str())) {
            const int n = doc.SelectByMaterial(g_app.set.material, ImGui::GetIO().KeyCtrl);
            Say(std::to_string(n) + " brush(es) with " + g_app.set.material);
        }
        if (ImGui::MenuItem(("Select every " + g_app.set.entityClass).c_str())) {
            const int n = doc.SelectByClass(g_app.set.entityClass, ImGui::GetIO().KeyCtrl);
            Say(std::to_string(n) + " " + g_app.set.entityClass + "(s)");
        }
        ImGui::MenuItem("Pick whole groups", nullptr, &doc.groupSelect);
        ImGui::MenuItem("Texture lock", nullptr, &doc.texLock);
        ImGui::Separator();
        if (ImGui::MenuItem("Hide the selection", "H", false, sel)) doc.HideSelection();
        if (ImGui::MenuItem("Hide the rest", "Shift+H", false, sel)) doc.HideUnselected();
        if (ImGui::MenuItem("Unhide all", "U")) doc.UnhideAll();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Tools")) {
        static const char* names[] = {"Select", "Block", "Entity", "Clip", "Faces", "Vertices"};
        static const char* keys[] = {"Shift+S", "Shift+B", "Shift+E", "Shift+X", "Shift+A", "Shift+V"};
        for (int i = 0; i < ToolCount; ++i)
            if (ImGui::MenuItem(names[i], keys[i], g_app.tool == i)) g_app.tool = static_cast<Tool>(i);
        ImGui::Separator();
        const bool b = doc.SelectedBrushes() > 0;
        if (ImGui::MenuItem("Carve others with the selection", "Ctrl+Shift+C", false, b)) CmdCarve();
        if (ImGui::MenuItem("Hollow", "Ctrl+H", false, b)) CmdHollow();
        if (ImGui::MenuItem("Group (func_group)", "Ctrl+G", false, b)) doc.GroupSelection("func_group");
        if (ImGui::MenuItem("Make detail (func_detail)", "Ctrl+T", false, b)) doc.GroupSelection("func_detail");
        if (ImGui::MenuItem("Make water (func_water)", nullptr, false, b)) doc.GroupSelection("func_water");
        if (ImGui::MenuItem("Make level exit (trigger_changelevel)", nullptr, false, b)) {
            doc.GroupSelection("trigger_changelevel");
            int ent = -1;
            doc.ForSelectedBrushes([&](int ei, int, Brush&) { ent = ei; });
            if (ent >= 0 && !doc.map.ents[static_cast<size_t>(ent)].Get("map")) doc.map.ents[static_cast<size_t>(ent)].Set("map", "");
            Say("a level exit: set its \"map\" (and \"spawn\") in Properties");
        }
        if (ImGui::MenuItem("Move to the world", "Ctrl+W", false, b)) doc.UngroupSelection();
        ImGui::Separator();
        const bool s = doc.HasSelection();
        if (ImGui::MenuItem("Rotate 90 right", "Ctrl+R", false, s)) CmdRotate(-90);
        if (ImGui::MenuItem("Rotate 90 left", "Ctrl+Shift+R", false, s)) CmdRotate(90);
        if (ImGui::MenuItem("Flip horizontally", "Ctrl+L", false, s)) CmdFlip(false);
        if (ImGui::MenuItem("Flip vertically", "Ctrl+I", false, s)) CmdFlip(true);
        if (ImGui::MenuItem("Snap to the grid", "Ctrl+B", false, s)) CmdSnapToGrid();
        if (ImGui::MenuItem("Transform...", "Ctrl+M", false, s)) CmdTransform();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Map")) {
        if (ImGui::MenuItem("Check for problems", "Alt+P")) RunCheck();
        if (ImGui::MenuItem("Build check (the world model)", "F7")) CmdBuild();
        if (ImGui::MenuItem("Run in the game...", "F9", false, !g_app.gameDir.empty())) g_runOpen = true;
        ImGui::Separator();
        {
            const std::string lvTitle = g_backdrop.loaded ? g_backdrop.title : std::string("the game level");
            if (ImGui::MenuItem(("Build into " + lvTitle).c_str(), "Ctrl+F7", false, g_backdrop.loaded)) CmdBuildInto();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Your brushes, where they are, go into the game level under the map: drawn with its textures and light,\n"
                                  "collided with, saved as its edited copy (Game\\mods\\packs\\Edited <level>; its objects stay, the level\n"
                                  "studio's edits too). Building again replaces the last build; Undo the last build puts the copy before it back.\n"
                                  "func_water brushes become the game's water. Other entities aren't taken (the build lists them).");
            if (ImGui::MenuItem("Undo the last build", nullptr, false, g_backdrop.loaded)) {
                std::string m;
                UndoLevelBuild(m);
                Say(m);
            }
            if (ImGui::MenuItem("Remove the edited copy of the level", nullptr, false, g_backdrop.loaded)) {
                std::string m;
                RemoveLevelBuild(m);
                Say(m);
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("Grid smaller", "[")) g_app.set.gridIdx = std::max(0, g_app.set.gridIdx - 1);
        if (ImGui::MenuItem("Grid bigger", "]")) g_app.set.gridIdx = std::min(kGridCount - 1, g_app.set.gridIdx + 1);
        ImGui::MenuItem("Snap to the grid", "Shift+W", &g_app.set.snap);
        ImGui::Separator();
        if (ImGui::MenuItem("Center on the selection", "Ctrl+E", false, doc.HasSelection())) CmdCenterOnSelection();
        if (ImGui::MenuItem("Show the whole map", "Ctrl+Shift+E")) FrameAll();
        if (ImGui::MenuItem("One view / four views", "Shift+Z")) g_app.maximized = g_app.maximized >= 0 ? -1 : g_app.lastView;
        ImGui::MenuItem("3D view in wireframe", nullptr, &g_app.set.wire3d);
        if (ImGui::MenuItem("3D view with the game's textures", "T", &g_app.set.tex3d)) g_app.doc.Touch();
        ImGui::Separator();
        ImGui::MenuItem("Game level: in the 3D view", nullptr, &g_backdrop.in3d, g_backdrop.loaded);
        ImGui::MenuItem("Game level: in the 2D views", nullptr, &g_backdrop.in2d, g_backdrop.loaded);
        ImGui::MenuItem("Game level: its objects", nullptr, &g_backdrop.objects, g_backdrop.loaded);
        ImGui::MenuItem("Game level: see in from outside", nullptr, &g_backdrop.cull, g_backdrop.loaded);
        if (ImGui::MenuItem("Game level: show all of it", nullptr, false, g_backdrop.loaded)) FrameBackdrop();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("Keys and mouse", "F1")) g_keysOpen = true;
        ImGui::MenuItem(g_app.gameDir.empty() ? "The game: not found" : ("The game: " + g_app.gameDir).c_str(), nullptr, false, false);
        ImGui::MenuItem(("Log: " + g_logPath).c_str(), nullptr, false, false);
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
}

void Toolbar() {
    ToolButton("Select", ToolSelect, "Select, move and resize (Shift+S). Shift+drag copies. Click again on a spot to pick what is under it.");
    ToolButton("Block", ToolBlock, "Draw new brushes in a 2D view (Shift+B); their depth follows the selection or the last block.");
    ToolButton("Entity", ToolEntity, "Place lights and the start point (Shift+E): click in a 2D view, or on a surface in 3D.");
    ToolButton("Clip", ToolClip, "Cut the selected brushes along a line drawn in a 2D view (Shift+X); Enter cuts, Tab picks the side kept.");
    ToolButton("Faces", ToolFaces, "Pick faces in the 3D view (Shift+A) to give them a material and texture placement.");
    ToolButton("Vertices", ToolVertex, "Drag the corners of the selected brushes in a 2D view (Shift+V); each brush is rebuilt around its corners.");
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70 * g_scale);
    static const char* grids[] = {"1", "2", "4", "8", "16", "32", "64", "128", "256"};
    ImGui::Combo("grid", &g_app.set.gridIdx, grids, kGridCount);
    ImGui::SameLine();
    ImGui::Checkbox("snap", &g_app.set.snap);
    ImGui::SameLine();
    ImGui::Checkbox("tex lock", &g_app.doc.texLock);
    ImGui::SameLine();
    ImGui::Checkbox("groups", &g_app.doc.groupSelect);
    if (g_app.tool == ToolBlock) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100 * g_scale);
        ImGui::Combo("shape", &g_app.set.prim, kPrimNames, PrimCount);
        if (g_app.set.prim == PrimStairs || g_app.set.prim == PrimRamp) {
            static const char* dirs[] = {"up to +x", "up to -x", "up to +y", "up to -y"};
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90 * g_scale);
            ImGui::Combo("##dir", &g_app.set.rampDir, dirs, 4);
        }
        if (g_app.set.prim == PrimStairs) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70 * g_scale);
            ImGui::InputInt("step", &g_app.set.stairStep, 0);
            g_app.set.stairStep = std::max(1, std::min(256, g_app.set.stairStep));
        }
        if (g_app.set.prim == PrimArch) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70 * g_scale);
            ImGui::SliderInt("pieces", &g_app.set.archSegments, 2, 24);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70 * g_scale);
            ImGui::InputDouble("thick", &g_app.set.archThick, 0, 0, "%.0f");
            g_app.set.archThick = std::max(1.0, g_app.set.archThick);
        }
    }
    if (g_app.tool == ToolEntity) {
        ImGui::SameLine();
        static const char* cls[] = {"light", "light_environment", "info_player_start", "info_teleport_destination", "info_null"};
        ImGui::SetNextItemWidth(170 * g_scale);
        if (ImGui::BeginCombo("class", g_app.set.entityClass.c_str())) {
            for (const char* c : cls)
                if (ImGui::Selectable(c, g_app.set.entityClass == c)) g_app.set.entityClass = c;
            ImGui::SeparatorText("game objects");
            for (const mapcore::PaletteEntry& p : mapcore::EntityPalette())
                if (ImGui::Selectable((std::string(p.cls) + "  " + p.what).c_str(), g_app.set.entityClass == p.cls)) g_app.set.entityClass = p.cls;
            ImGui::EndCombo();
        }
    }
    if (g_app.tool == ToolClip) {
        ImGui::SameLine();
        ImGui::RadioButton("keep both", &g_app.set.clipKeep, 0);
        ImGui::SameLine();
        ImGui::RadioButton("front", &g_app.set.clipKeep, 1);
        ImGui::SameLine();
        ImGui::RadioButton("back", &g_app.set.clipKeep, 2);
        ImGui::SameLine();
        if (ImGui::Button("Cut (Enter)")) ApplyClip();
    }
}

// the four views with draggable splitters
float g_splitX = 0.5f, g_splitY = 0.5f;
void ViewCell(int which, ImVec2 size) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    char id[16];
    std::snprintf(id, sizeof(id), "cell%d", which);
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (which == 0) Draw3DView(avail, false);
    else Draw2DView(which - 1, avail);
    if (ImGui::IsWindowHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Middle)) g_app.maximized = g_app.maximized >= 0 ? -1 : which;
    ImGui::EndChild();
    ImGui::PopStyleVar();
}
void Views(ImVec2 size) {
    if (g_app.maximized >= 0) {
        ViewCell(g_app.maximized, size);
        return;
    }
    const float gap = 4;
    const float w0 = std::floor((size.x - gap) * g_splitX), w1 = size.x - gap - w0;
    const float h0 = std::floor((size.y - gap) * g_splitY), h1 = size.y - gap - h0;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    // Hammer's layout: 3D, top / front, side
    ImGui::SetCursorScreenPos(o);
    ViewCell(0, ImVec2(w0, h0));
    ImGui::SetCursorScreenPos(ImVec2(o.x + w0 + gap, o.y));
    ViewCell(1, ImVec2(w1, h0));
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + h0 + gap));
    ViewCell(2, ImVec2(w0, h1));
    ImGui::SetCursorScreenPos(ImVec2(o.x + w0 + gap, o.y + h0 + gap));
    ViewCell(3, ImVec2(w1, h1));
    // splitters
    ImGui::SetCursorScreenPos(ImVec2(o.x + w0, o.y));
    ImGui::InvisibleButton("splitx", ImVec2(gap, size.y));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (ImGui::IsItemActive()) g_splitX = std::max(0.15f, std::min(0.85f, g_splitX + ImGui::GetIO().MouseDelta.x / size.x));
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + h0));
    ImGui::InvisibleButton("splity", ImVec2(size.x, gap));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    if (ImGui::IsItemActive()) g_splitY = std::max(0.15f, std::min(0.85f, g_splitY + ImGui::GetIO().MouseDelta.y / size.y));
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + size.y));
    ImGui::Dummy(ImVec2(0, 0));
}

void Shortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    Doc& doc = g_app.doc;
    const bool c = io.KeyCtrl, s = io.KeyShift, a = io.KeyAlt;
    auto K = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    if (c && !s && K(ImGuiKey_N)) Ask(Act::New);
    if (c && !s && K(ImGuiKey_O)) Ask(Act::Open);
    if (c && !s && K(ImGuiKey_S)) Save();
    if (c && s && K(ImGuiKey_S)) {
        const std::string p = FileDialog(true, doc.path);
        if (!p.empty()) SaveFile(p);
    }
    if (c && !s && K(ImGuiKey_Z)) doc.Undo();
    if ((c && K(ImGuiKey_Y)) || (c && s && K(ImGuiKey_Z))) doc.Redo();
    if (c && K(ImGuiKey_X)) CmdCopy(true);
    if (c && K(ImGuiKey_C) && !s) CmdCopy(false);
    if (c && K(ImGuiKey_V)) CmdPaste(s);
    if (K(ImGuiKey_Delete)) CmdDelete();
    if (c && K(ImGuiKey_D)) CmdDuplicate();
    if (c && K(ImGuiKey_A)) doc.SelectAll();
    if (K(ImGuiKey_Escape)) {
        doc.ClearSelection();
        g_app.tool = g_app.tool == ToolClip ? ToolSelect : g_app.tool;
    }
    if (c && s && K(ImGuiKey_C)) CmdCarve();
    if (c && K(ImGuiKey_H)) CmdHollow();
    if (c && K(ImGuiKey_G)) doc.GroupSelection("func_group");
    if (c && K(ImGuiKey_T)) doc.GroupSelection("func_detail");
    if (c && K(ImGuiKey_W)) doc.UngroupSelection();
    if (c && K(ImGuiKey_R)) CmdRotate(s ? 90 : -90);
    if (c && !s && K(ImGuiKey_L)) CmdFlip(false);
    if (c && s && K(ImGuiKey_L) && !g_app.gameDir.empty()) g_levelsOpen = true;
    if (c && s && K(ImGuiKey_O) && !g_app.gameDir.empty()) g_objectsOpen = true;
    if (c && K(ImGuiKey_I)) CmdFlip(true);
    if (c && K(ImGuiKey_B)) CmdSnapToGrid();
    if (c && !s && K(ImGuiKey_E)) CmdCenterOnSelection();
    if (c && s && K(ImGuiKey_E)) FrameAll();
    if (a && K(ImGuiKey_P)) RunCheck();
    if (c && K(ImGuiKey_F7) && g_backdrop.loaded) CmdBuildInto();
    else if (K(ImGuiKey_F7)) CmdBuild();
    if (K(ImGuiKey_F1)) g_keysOpen = true;
    if (c && K(ImGuiKey_M) && doc.HasSelection()) CmdTransform();
    if (K(ImGuiKey_F9) && !g_app.gameDir.empty()) g_runOpen = true;
    if (!c && !a) {
        // plain keys: not while flying the 3D camera (WASD, Q, E with Shift for speed)
        const bool flying = g_app.lastView == 0 && (ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsKeyDown(ImGuiKey_W) || ImGui::IsKeyDown(ImGuiKey_A) ||
                                                    ImGui::IsKeyDown(ImGuiKey_S) || ImGui::IsKeyDown(ImGuiKey_D));
        if (s && !flying) {
            if (K(ImGuiKey_S)) g_app.tool = ToolSelect;
            if (K(ImGuiKey_B)) g_app.tool = ToolBlock;
            if (K(ImGuiKey_E)) g_app.tool = ToolEntity;
            if (K(ImGuiKey_X)) g_app.tool = ToolClip;
            if (K(ImGuiKey_A)) g_app.tool = ToolFaces;
            if (K(ImGuiKey_V)) g_app.tool = ToolVertex;
            if (K(ImGuiKey_W)) g_app.set.snap = !g_app.set.snap;
            if (K(ImGuiKey_Z)) g_app.maximized = g_app.maximized >= 0 ? -1 : g_app.lastView;
            if (K(ImGuiKey_H)) doc.HideUnselected();
        }
        if (!s) {
            if (K(ImGuiKey_LeftBracket)) g_app.set.gridIdx = std::max(0, g_app.set.gridIdx - 1);
            if (K(ImGuiKey_RightBracket)) g_app.set.gridIdx = std::min(kGridCount - 1, g_app.set.gridIdx + 1);
            if (K(ImGuiKey_H)) doc.HideSelection();
            if (K(ImGuiKey_U)) doc.UnhideAll();
            if (K(ImGuiKey_T)) g_app.set.tex3d = !g_app.set.tex3d, doc.Touch();
            if (g_app.tool == ToolClip && (K(ImGuiKey_Enter) || K(ImGuiKey_KeypadEnter))) ApplyClip();
            if (g_app.tool == ToolClip && K(ImGuiKey_Tab)) g_app.set.clipKeep = (g_app.set.clipKeep + 1) % 3;
        }
    }
}

void Dialogs() {
    Doc& doc = g_app.doc;
    // unsaved changes
    if (g_pending != Act::None && !ImGui::IsPopupOpen("Unsaved changes")) ImGui::OpenPopup("Unsaved changes");
    if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s has changes that are not saved.", doc.path.empty() ? "This map" : doc.path.c_str());
        if (ImGui::Button("Save them")) {
            if (Save()) {
                const Act a = g_pending;
                g_pending = Act::None;
                ImGui::CloseCurrentPopup();
                Do(a, g_pendingPath);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Drop them")) {
            Autosave(true);  // still kept, in the autosaves
            const Act a = g_pending;
            g_pending = Act::None;
            ImGui::CloseCurrentPopup();
            Do(a, g_pendingPath);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            g_pending = Act::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::TextDisabled("(dropped changes still go into an autosave first)");
        ImGui::EndPopup();
    }
    // the file changed on disk
    if (g_changedOnDisk && !ImGui::IsPopupOpen("Changed on disk")) ImGui::OpenPopup("Changed on disk");
    if (ImGui::BeginPopupModal("Changed on disk", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Another program changed %s.", doc.path.c_str());
        if (ImGui::Button("Load its version")) {
            Autosave(true);
            g_changedOnDisk = false;
            ImGui::CloseCurrentPopup();
            OpenFile(doc.path);
        }
        ImGui::SameLine();
        if (ImGui::Button("Keep mine (save over it later)")) {
            g_fileTime = WriteTime(doc.path);
            g_changedOnDisk = false;
            doc.dirty = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    // recovery after a crash
    static bool recoveryShown = false;
    if (!g_recovery.empty() && !recoveryShown) {
        ImGui::OpenPopup("Recover");
        recoveryShown = true;
    }
    if (ImGui::BeginPopupModal("Recover", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("The editor did not close normally last time. These were saved automatically:");
        for (const auto& r : g_recovery) {
            SYSTEMTIME st;
            FILETIME lt;
            FileTimeToLocalFileTime(&r.second, &lt);
            FileTimeToSystemTime(&lt, &st);
            char lab[400];
            std::snprintf(lab, sizeof(lab), "%04d-%02d-%02d %02d:%02d  %s", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, r.first.c_str());
            if (ImGui::Selectable(lab)) {
                OpenFile(r.first);
                g_app.doc.path.clear();  // a recovered copy: Save asks where it goes
                g_app.doc.dirty = true;
                g_recovery.clear();
                ImGui::CloseCurrentPopup();
            }
        }
        if (ImGui::Button("None of them")) {
            g_recovery.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    // run in the game
    if (g_runOpen) ImGui::OpenPopup("Run in the game"), g_runOpen = false;
    if (ImGui::BeginPopupModal("Run in the game", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("The map goes into one of the game's map slots (Game\\mods\\maps\\<slot>.map,\nthe old one kept as .bak) and the game starts in it.");
        for (int i = 0; i < 9; ++i) {
            const std::string lab = SlotName(i) + (i == 8 ? " (the debug box)" : "") + (Exists(SlotPath(i)) ? "  - in use" : "");
            ImGui::RadioButton(lab.c_str(), &g_runSlot, i);
        }
        if (ImGui::Button("Run")) {
            RunInGame(g_runSlot);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void StatusBar() {
    Doc& doc = g_app.doc;
    std::string left = g_app.status;
    char right[256];
    Vec3 lo, hi;
    std::string sel = "nothing selected";
    if (doc.SelectionBounds(lo, hi)) {
        char b[128];
        std::snprintf(b, sizeof(b), "%d brush(es) %d entit(ies)  %g x %g x %g", doc.SelectedBrushes(), doc.SelectedPoints(), hi.x - lo.x, hi.y - lo.y, hi.z - lo.z);
        sel = b;
    }
    std::snprintf(right, sizeof(right), "%s   |   %s%s", sel.c_str(), doc.path.empty() ? "untitled" : BaseName(doc.path).c_str(), doc.dirty ? " *" : "");
    ImGui::Separator();
    ImGui::TextUnformatted(left.c_str());
    ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 20, ImGui::GetWindowWidth() - ImGui::CalcTextSize(right).x - 16));
    ImGui::TextUnformatted(right);
}


// ---------------------------------------------------------------- windows
void LevelsWindow() {
    if (!g_levelsOpen) return;
    ImGui::SetNextWindowSize(ImVec2(520 * g_scale, 560 * g_scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.97f);
    if (!ImGui::Begin("Game levels", &g_levelsOpen)) {
        ImGui::End();
        return;
    }
    ImGui::TextWrapped("Any of the game's levels can lie under your map, to scale and in place: build over it, "
                       "next to it, or copy its layout into brushes. It is never written into the .map (the map only "
                       "remembers its name). The level's own objects are edited in the launcher's Levels tab.");
    static char filter[64] = "";
    static int pick = -1;
    const std::vector<BackdropLevel>& lv = BackdropLevels(g_app.gameDir);
    if (lv.empty()) {
        ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "The game's archives (data\\index.ind) could not be read.");
        ImGui::End();
        return;
    }
    ImGui::SetNextItemWidth(220 * g_scale);
    ImGui::InputTextWithHint("##filter", "filter (name or title)", filter, sizeof(filter));
    ImGui::SameLine();
    if (g_backdrop.loaded) ImGui::Text("under the map: %s", g_backdrop.title.c_str());
    else ImGui::TextDisabled("no level under the map");
    const float listH = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 4.2f;
    ImGui::BeginChild("levels", ImVec2(0, std::max(120.0f, listH)), true);
    static const char* kinds[] = {"Story", "Unused", "Xbox prototype"};
    for (int k = 0; k < 3; ++k) {
        bool header = false;
        for (size_t i = 0; i < lv.size(); ++i) {
            if (lv[i].kind != k) continue;
            std::string low = lv[i].title, f = filter;
            for (char& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            for (char& ch : f) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (!f.empty() && low.find(f) == std::string::npos) continue;
            if (!header) ImGui::SeparatorText(kinds[k]), header = true;
            const bool cur = g_backdrop.loaded && g_backdrop.name == BackdropKey(lv[i]);
            if (ImGui::Selectable((lv[i].title + (cur ? "   (under the map)" : "") + "##" + std::to_string(i)).c_str(), pick == static_cast<int>(i),
                                  ImGuiSelectableFlags_AllowDoubleClick)) {
                pick = static_cast<int>(i);
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) g_levelLoad = pick;
            }
        }
    }
    ImGui::EndChild();
    const bool ok = pick >= 0 && pick < static_cast<int>(lv.size());
    if (!ok) ImGui::BeginDisabled();
    if (ImGui::Button("Put it under the map")) g_levelLoad = pick;
    ImGui::SameLine();
    if (ImGui::Button("Start a new map over it")) g_levelLoad = pick, g_levelNew = true;
    if (!ok) ImGui::EndDisabled();
    ImGui::SameLine();
    if (!g_backdrop.loaded) ImGui::BeginDisabled();
    if (ImGui::Button("Take it away")) {
        ClearBackdrop();
        Entity* w = g_app.doc.map.World();
        if (w->Get("ptle_backdrop")) {
            g_app.doc.Begin("No game level");
            g_app.doc.map.World()->Erase("ptle_backdrop");
        }
        Say("no game level under the map");
    }
    ImGui::SameLine();
    if (ImGui::Button("Show all of it")) FrameBackdrop();
    ImGui::Checkbox("3D view", &g_backdrop.in3d);
    ImGui::SameLine();
    ImGui::Checkbox("2D views", &g_backdrop.in2d);
    ImGui::SameLine();
    ImGui::Checkbox("its objects", &g_backdrop.objects);
    ImGui::SameLine();
    ImGui::Checkbox("see in", &g_backdrop.cull);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The 3D view leaves out the level's surfaces seen from behind: its outer walls and sky\nbecome see-through from outside.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120 * g_scale);
    ImGui::SliderFloat("opacity", &g_backdrop.opacity, 0.15f, 1.0f, "%.2f");
    if (!g_backdrop.loaded) ImGui::EndDisabled();
    ImGui::End();
    if (g_levelLoad >= 0 && g_levelLoad < static_cast<int>(lv.size()) ) {
        const BackdropLevel L = lv[static_cast<size_t>(g_levelLoad)];
        const bool fresh = g_levelNew;
        g_levelLoad = -1, g_levelNew = false;
        std::string msg;
        SetCursor(LoadCursor(nullptr, IDC_WAIT));
        if (!LoadBackdrop(g_app.gameDir, L, msg)) {
            Say(msg);
            return;
        }
        if (fresh) {
            if (g_app.doc.dirty) Autosave(true), msg += "  (the map you had went into an autosave)";
            // a new map: nothing but the start point, where the level's own start is (if it has one)
            Map m;
            Entity* w = m.World();
            w->Set("ptle_backdrop", BackdropKey(L));
            Entity st;
            st.Set("classname", "info_player_start");
            Vec3 at = (g_backdrop.lo + g_backdrop.hi) * 0.5;
            for (const BackdropMarker& mk : g_backdrop.markers)
                if (mk.label.find("PlayerStart") != std::string::npos) {
                    at = mk.at;
                    break;
                }
            st.SetOrigin(mapcore::V(std::nearbyint(at.x), std::nearbyint(at.y), std::nearbyint(at.z) + 24));
            m.ents.push_back(st);
            Entity light;
            light.Set("classname", "light_environment");
            light.SetOrigin(mapcore::V(std::nearbyint(at.x), std::nearbyint(at.y), std::nearbyint(at.z) + 512));
            m.ents.push_back(light);
            g_app.doc.New(m);
            g_fileTime = {};
        } else {
            Entity* w = g_app.doc.map.World();
            if (!w->Get("ptle_backdrop") || BackdropKey(L) != w->Get("ptle_backdrop")) {
                g_app.doc.Begin("Game level " + L.name);
                g_app.doc.map.World()->Set("ptle_backdrop", BackdropKey(L));
            }
        }
        FrameBackdrop();
        Say(msg);
    }
}

void KeysWindow() {
    if (!g_keysOpen) return;
    ImGui::SetNextWindowSize(ImVec2(560 * g_scale, 520 * g_scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.97f);
    if (!ImGui::Begin("Keys and mouse", &g_keysOpen)) {
        ImGui::End();
        return;
    }
    struct Row {
        const char *key, *what;
    };
    static const Row rows[] = {
        {"", "2D views"},
        {"Left click / drag", "pick (again on the same spot: what is under it) / move the selection, or a box to pick several"},
        {"Shift+drag", "a copy moves"},
        {"Handles", "resize (Select tool)"},
        {"Right drag, wheel", "pan, zoom"},
        {"Arrows (Shift: 1 unit)", "nudge the selection by the grid"},
        {"Right click", "the selection's menu"},
        {"", "3D view"},
        {"Right drag + WASD / Q E", "look and fly (Shift faster); keys keep working while a button is held"},
        {"Wheel, middle drag", "move along the view, slide"},
        {"Left click / drag", "pick / move the selection over the floor (or a wall's plane); fly while dragging to carry it"},
        {"Alt+click", "the face's material becomes the current one"},
        {"Alt+right click", "the current material goes on the face"},
        {"", "Tools"},
        {"Shift+S B E X A V", "Select, Block, Entity, Clip, Faces, Vertices"},
        {"Enter, Tab (Clip)", "cut, which side is kept"},
        {"[  ]", "grid smaller / bigger;  Shift+W snap"},
        {"", "Edit"},
        {"Ctrl+Z / Ctrl+Y", "undo / redo"},
        {"Ctrl+X C V, Ctrl+Shift+V", "cut, copy, paste, paste in place"},
        {"Ctrl+D, Del", "duplicate, delete"},
        {"Ctrl+M", "Transform (exact move, rotate, scale)"},
        {"Ctrl+R / Ctrl+Shift+R", "rotate 90 right / left"},
        {"Ctrl+L / Ctrl+I", "flip horizontally / vertically"},
        {"Ctrl+B", "snap the selection to the grid"},
        {"Ctrl+Shift+C, Ctrl+H", "carve, hollow"},
        {"Ctrl+G / Ctrl+T / Ctrl+W", "group, detail, back to the world"},
        {"H / Shift+H / U", "hide the selection / the rest, unhide all"},
        {"", "Map"},
        {"Ctrl+E / Ctrl+Shift+E", "center on the selection / show the whole map"},
        {"Shift+Z", "one view / four views"},
        {"T", "the 3D view with the game's textures, or flat colours"},
        {"Ctrl+Shift+L", "the game's levels (build over one)"},
        {"Alt+P, F7, F9", "check, build check, run in the game"},
        {"Ctrl+F7", "build into the game level under the map (its edited copy)"},
        {"Ctrl+S, Ctrl+O, Ctrl+N", "save, open, new"},
    };
    if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthFixed, 210 * g_scale);
        ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch);
        for (const Row& r : rows) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (!*r.key) {
                ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "%s", r.what);
                continue;
            }
            ImGui::TextUnformatted(r.key);
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", r.what);
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

void TransformWindow() {
    if (!g_xformOpen) return;
    ImGui::OpenPopup("Transform");
    g_xformOpen = false;
}
void TransformPopup() {
    static double mv[3] = {0, 0, 0}, rot[3] = {0, 0, 0}, sc[3] = {100, 100, 100};
    static int about = 0;
    if (!ImGui::BeginPopupModal("Transform", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    Doc& doc = g_app.doc;
    Vec3 lo, hi;
    const bool any = doc.SelectionBounds(lo, hi);
    ImGui::TextDisabled("the selection: %g x %g x %g at %g %g %g", hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, lo.x, lo.y, lo.z);
    ImGui::SetNextItemWidth(260 * g_scale);
    ImGui::InputScalarN("move (x y z)", ImGuiDataType_Double, mv, 3, nullptr, nullptr, "%.3g");
    ImGui::SetNextItemWidth(260 * g_scale);
    ImGui::InputScalarN("rotate (degrees about x y z)", ImGuiDataType_Double, rot, 3, nullptr, nullptr, "%.3g");
    ImGui::SetNextItemWidth(260 * g_scale);
    ImGui::InputScalarN("scale (%)", ImGuiDataType_Double, sc, 3, nullptr, nullptr, "%.4g");
    ImGui::RadioButton("about the selection's centre", &about, 0);
    ImGui::SameLine();
    ImGui::RadioButton("about 0 0 0", &about, 1);
    ImGui::Checkbox("texture lock", &doc.texLock);
    bool apply = ImGui::Button("Apply");
    ImGui::SameLine();
    if (ImGui::Button("Reset")) {
        for (int k = 0; k < 3; ++k) mv[k] = 0, rot[k] = 0, sc[k] = 100;
    }
    ImGui::SameLine();
    if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) apply = true;
    if (apply && any) {
        const Vec3 c = about == 0 ? (lo + hi) * 0.5 : mapcore::V(0, 0, 0);
        bool bad = false;
        for (int k = 0; k < 3; ++k) bad |= std::fabs(sc[k]) < 0.01;
        if (bad) {
            Say("a scale of 0 flattens the brushes: not done");
        } else {
            mapcore::Xform x = mapcore::ScaleAbout(mapcore::V(sc[0] / 100, sc[1] / 100, sc[2] / 100), c);
            for (int k = 0; k < 3; ++k)
                if (rot[k] != 0) x = mapcore::Compose(mapcore::RotationAbout(k, rot[k], c), x);
            x = mapcore::Compose(mapcore::Translation(mapcore::V(mv[0], mv[1], mv[2])), x);
            if (doc.TransformSelection(x, "Transform")) Say("transformed");
            else Say("a brush would break: not transformed");
        }
    }
    ImGui::EndPopup();
}

void DrawUi() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::Begin("##editor", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    MenuBar();
    Toolbar();
    ImGui::NewLine();
    const float statusH = ImGui::GetTextLineHeightWithSpacing() * 1.6f;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    float side = std::max(240.0f * g_scale, std::min(g_app.set.sidebar * g_scale, avail.x * 0.5f));
    const ImVec2 viewsSize(avail.x - side - 6, avail.y - statusH);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    Views(viewsSize);
    // the side panel and its splitter
    ImGui::SetCursorScreenPos(ImVec2(p.x + viewsSize.x, p.y));
    ImGui::InvisibleButton("splitside", ImVec2(6, viewsSize.y));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (ImGui::IsItemActive()) g_app.set.sidebar = std::max(240.0f, g_app.set.sidebar - io.MouseDelta.x / g_scale);
    ImGui::SetCursorScreenPos(ImVec2(p.x + viewsSize.x + 6, p.y));
    ImGui::BeginChild("sidebar", ImVec2(side, viewsSize.y));
    DrawSidebar();
    ImGui::EndChild();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + viewsSize.y));
    StatusBar();
    Shortcuts();
    Dialogs();
    LevelsWindow();
    GameObjectsWindow();
    KeysWindow();
    TransformWindow();
    TransformPopup();
    ImGui::End();
}

// ---------------------------------------------------------------- window / device
LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
        case WM_SIZE:
            if (w != SIZE_MINIMIZED) g_newW = LOWORD(l), g_newH = HIWORD(l), g_resetPending = true;
            return 0;
        case WM_SYSCOMMAND:
            if ((w & 0xFFF0) == SC_KEYMENU) return 0;
            break;
        case WM_CLOSE:
            Ask(Act::Exit);  // asks first when there is unsaved work
            return 0;
        case WM_DROPFILES: {
            char path[MAX_PATH];
            if (DragQueryFileA(reinterpret_cast<HDROP>(w), 0, path, MAX_PATH)) Ask(Act::OpenPath, path);
            DragFinish(reinterpret_cast<HDROP>(w));
            return 0;
        }
        case WM_ACTIVATEAPP:
            if (!w) Autosave(false);
            break;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: break;
    }
    return DefWindowProcA(h, m, w, l);
}

bool CreateDevice() {
    g_d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!g_d3d) return false;
    g_pp.Windowed = TRUE;
    g_pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    g_pp.BackBufferFormat = D3DFMT_UNKNOWN;
    g_pp.EnableAutoDepthStencil = FALSE;
    g_pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    // FPU_PRESERVE: Direct3D would otherwise drop the FPU to single precision and every brush
    // computed here would be up to 1/32 of a unit off
    HRESULT hr = g_d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &g_pp, &g_dev);
    if (FAILED(hr))
        hr = g_d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_hwnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &g_pp, &g_dev);
    return SUCCEEDED(hr);
}
void ResetDevice() {
    ImGui_ImplDX9_InvalidateDeviceObjects();
    Views3DDeviceLost();
    if (g_dev->Reset(&g_pp) == D3DERR_INVALIDCALL) return;
    ImGui_ImplDX9_CreateDeviceObjects();
}

// ---------------------------------------------------------------- test hook
// "--script <file>": one command per frame (open <path>, select <ent> <brush>, selectall, tool <n>,
// carve, hollow <w>, check, build, nudge x y z, undo, view <n|-1>, wait <frames>, shot <bmp>, quit)
std::vector<std::string> g_script;
size_t g_scriptAt = 0;
int g_scriptWait = 0;
std::string g_shotPath;
void SaveShot(const std::string& path) {
    IDirect3DSurface9 *bb = nullptr, *sys = nullptr;
    D3DSURFACE_DESC d;
    if (FAILED(g_dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    bb->GetDesc(&d);
    g_dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr);
    if (sys && SUCCEEDED(g_dev->GetRenderTargetData(bb, sys))) {
        D3DLOCKED_RECT lr;
        sys->LockRect(&lr, nullptr, D3DLOCK_READONLY);
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            BITMAPFILEHEADER fh = {};
            BITMAPINFOHEADER ih = {};
            ih.biSize = sizeof(ih);
            ih.biWidth = static_cast<LONG>(d.Width);
            ih.biHeight = -static_cast<LONG>(d.Height);
            ih.biPlanes = 1;
            ih.biBitCount = 32;
            fh.bfType = 0x4D42;
            fh.bfOffBits = sizeof(fh) + sizeof(ih);
            fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
            std::fwrite(&fh, sizeof(fh), 1, f);
            std::fwrite(&ih, sizeof(ih), 1, f);
            for (UINT y = 0; y < d.Height; ++y) std::fwrite(static_cast<char*>(lr.pBits) + y * lr.Pitch, 4, d.Width, f);
            std::fclose(f);
        }
        sys->UnlockRect();
    }
    if (sys) sys->Release();
    bb->Release();
}
void ScriptStep() {
    if (g_scriptAt >= g_script.size() || --g_scriptWait > 0) return;
    const std::string line = g_script[g_scriptAt++];
    Log("script: %s", line.c_str());
    char a[512] = "";
    int i = 0, j = 0;
    double x = 0, y = 0, z = 0;
    Doc& doc = g_app.doc;
    g_scriptWait = 2;
    if (std::sscanf(line.c_str(), "open %511[^\n]", a) == 1) OpenFile(a);
    else if (std::sscanf(line.c_str(), "select %d %d", &i, &j) == 2) j < 0 ? doc.SelectEntity(i, true) : doc.SelectBrush(i, j, true);
    else if (line == "selectall") doc.SelectAll();
    else if (line == "none") doc.ClearSelection();
    else if (std::sscanf(line.c_str(), "tool %d", &i) == 1) g_app.tool = static_cast<Tool>(i);
    else if (line == "carve") CmdCarve();
    else if (std::sscanf(line.c_str(), "hollow %lf", &x) == 1) g_app.set.hollowWall = x, CmdHollow();
    else if (line == "check") RunCheck();
    else if (line == "build") CmdBuild();
    else if (line == "buildinto") CmdBuildInto();
    else if (std::sscanf(line.c_str(), "slot %d", &i) == 1 && i >= 0 && i < 9) {
        const std::string p = SlotPath(i);
        if (Exists(p)) OpenFile(p);
        else OpenSlot(p);
    }
    else if (line == "undobuild") {
        std::string m;
        UndoLevelBuild(m);
        Say(m);
    }
    else if (line == "undo") doc.Undo();
    else if (std::sscanf(line.c_str(), "nudge %lf %lf %lf", &x, &y, &z) == 3) doc.Nudge(mapcore::V(x, y, z));
    else if (std::sscanf(line.c_str(), "rotate %lf", &x) == 1) CmdRotate(x);
    else if (std::sscanf(line.c_str(), "view %d", &i) == 1) g_app.maximized = i;
    else if (std::sscanf(line.c_str(), "wait %d", &i) == 1) g_scriptWait = i;
    else if (std::sscanf(line.c_str(), "shot %511[^\n]", a) == 1) g_shotPath = a;
    else if (std::sscanf(line.c_str(), "saveas %511[^\n]", a) == 1) SaveFile(a);
    else if (line == "center") CmdCenterOnSelection();
    else if (line == "frame") FrameAll();
    else if (line == "levels") g_levelsOpen = true;
    else if (line == "objects") g_objectsOpen = true;
    else if (std::sscanf(line.c_str(), "objlevel %511s", a) == 1) {
        const char* f = std::strchr(line.c_str() + 9, ' ');
        GameObjectsOpen(a, f ? f + 1 : "");
    }
    else if (std::sscanf(line.c_str(), "level %511[^\n]", a) == 1) {
        std::string m;
        if (LoadBackdropByName(g_app.gameDir, a, m)) FrameBackdrop();
        Say(m);
    } else if (std::sscanf(line.c_str(), "newover %511s", a) == 1) {
        const std::vector<BackdropLevel>& lv = BackdropLevels(g_app.gameDir);
        for (size_t k = 0; k < lv.size(); ++k)
            if (lv[k].name == a && !lv[k].proto) g_levelLoad = static_cast<int>(k), g_levelNew = true, g_levelsOpen = true;
    } else if (line == "keys") g_keysOpen = true;
    else if (line == "pond") Do(Act::NewPond, "");
    else if (std::sscanf(line.c_str(), "slot %d", &i) == 1) OpenSlot(SlotPath(i));
    else if (std::sscanf(line.c_str(), "prim %d", &i) == 1) g_app.set.prim = i;
    else if (double q[6]; std::sscanf(line.c_str(), "addprimat %lf %lf %lf %lf %lf %lf", &q[0], &q[1], &q[2], &q[3], &q[4], &q[5]) == 6) {
        const std::vector<Brush> bs = MakePrimsAt(mapcore::V(q[0], q[1], q[2]), mapcore::V(q[3], q[4], q[5]));
        doc.AddBrushes(bs, "Add");
    } else if (std::sscanf(line.c_str(), "addprim %lf %lf %lf", &x, &y, &z) == 3) {
        const std::vector<Brush> bs = MakePrimsAt(mapcore::V(0, 0, 0), mapcore::V(x, y, z));
        doc.AddBrushes(bs, "Add");
        Say("added " + std::to_string(bs.size()) + " brush(es)");
    } else if (line == "transform") CmdTransform();
    else if (double q[5] = {0, 0, 0, 45, -30}; std::sscanf(line.c_str(), "cam %lf %lf %lf %lf %lf", &q[0], &q[1], &q[2], &q[3], &q[4]) >= 3) {
        SetCam(q[0], q[1], q[2], q[3], q[4]);
    }
    else if (line == "quit") g_quit = true;
}

}  // namespace

// ---------------------------------------------------------------- shared helpers and commands
void Log(const char* fmt, ...) {
    if (!g_log) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::fprintf(g_log, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_log, fmt, ap);
    va_end(ap);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}
void Say(const std::string& s) {
    g_app.status = s;
    g_app.statusAt = Now();
    Log("%s", s.c_str());
}

void CmdCopy(bool cut) {
    if (!g_app.doc.HasSelection()) return;
    ImGui::SetClipboardText(g_app.doc.CopySelection().c_str());
    if (cut) g_app.doc.DeleteSelection();
    Say(cut ? "cut to the clipboard" : "copied to the clipboard (as .map text)");
}
void CmdPaste(bool inPlace) {
    const char* t = ImGui::GetClipboardText();
    if (!t || !*t) {
        Say("the clipboard is empty");
        return;
    }
    std::string msg;
    const double g = std::max(Grid(), 16.0);
    g_app.doc.Paste(t, inPlace ? mapcore::V(0, 0, 0) : mapcore::V(g, g, 0), msg);
    Say(msg);
}
// rotations and flips happen in the plane of the 2D view last used (the top view for the 3D one)
void PlaneAxes(int& u, int& v, int& d) {
    static const int ax[3][3] = {{0, 1, 2}, {1, 2, 0}, {0, 2, 1}};
    const int w = g_app.lastView >= 1 && g_app.lastView <= 3 ? g_app.lastView - 1 : 0;
    u = ax[w][0], v = ax[w][1], d = ax[w][2];
}
void CmdRotate(double deg) {
    Vec3 lo, hi;
    if (!g_app.doc.SelectionBounds(lo, hi)) return;
    int u, v, d;
    PlaneAxes(u, v, d);
    Vec3 c = (lo + hi) * 0.5;
    for (int k = 0; k < 3; ++k) c[k] = Snap(c[k]);
    // the axis points at the viewer in every view, so "right" turns clockwise on screen
    const double sign = d == 1 ? -1 : 1;  // the side view looks along +y
    if (!g_app.doc.TransformSelection(mapcore::RotationAbout(d, deg * sign, c), "Rotate")) Say("a brush would break: not rotated");
}
void CmdFlip(bool vertical) {
    Vec3 lo, hi;
    if (!g_app.doc.SelectionBounds(lo, hi)) return;
    int u, v, d;
    PlaneAxes(u, v, d);
    Vec3 s = mapcore::V(1, 1, 1);
    s[vertical ? v : u] = -1;
    if (!g_app.doc.TransformSelection(mapcore::ScaleAbout(s, (lo + hi) * 0.5), "Flip")) Say("a brush would break: not flipped");
}
void CmdCarve() {
    const int n = g_app.doc.Carve();
    Say(n ? "carved " + std::to_string(n) + " brush(es)" : "the selection touches nothing to carve");
}
void CmdHollow() {
    const int n = g_app.doc.HollowSelection(g_app.set.hollowWall);
    Say(n ? "hollowed " + std::to_string(n) + " brush(es)" : "nothing hollowed (too thin for the wall?)");
}
void CmdSnapToGrid() {
    Vec3 lo, hi;
    if (!g_app.doc.SelectionBounds(lo, hi)) return;
    Vec3 d;
    for (int k = 0; k < 3; ++k) d[k] = std::nearbyint(lo[k] / Grid()) * Grid() - lo[k];
    g_app.doc.TransformSelection(mapcore::Translation(d), "Snap to grid");
}
void CmdCenterOnSelection() {
    Vec3 lo, hi;
    if (!g_app.doc.SelectionBounds(lo, hi)) return;
    CenterViewsOn(lo, hi);
    Look3DAt(lo, hi);
}
void CmdDelete() { g_app.doc.DeleteSelection(); }
void CmdTransform() {
    if (g_app.doc.HasSelection()) g_xformOpen = true;
}
void CmdDuplicate() {
    const double g = std::max(Grid(), 16.0);
    g_app.doc.DuplicateSelection(mapcore::V(g, g, 0));
}
void CmdBuildInto() {
    std::string msg;
    const double t0 = Now();
    // the map's own errors first (broken brushes are left out of a build: say so); a missing start point
    // doesn't matter here (the level keeps its own)
    int errors = 0;
    for (const mapcore::Problem& p : mapcore::CheckMap(g_app.doc.map))
        if (p.severity == mapcore::Problem::Error && p.fix != mapcore::Problem::AddStart) ++errors;
    bool ok = false;
    try {
        ok = BuildIntoLevel(g_app.doc.map, msg);
    } catch (const std::exception& e) {
        msg = std::string("unexpected error: ") + e.what() + " (the level's copy is as it was).";
    }
    if (errors) msg += " The map has " + std::to_string(errors) + " error(s) (Alt+P lists them): what they are about was left out.";
    char b[64];
    std::snprintf(b, sizeof(b), " (%.2f s)", Now() - t0);
    g_app.buildLog = (ok ? "" : "Not built: ") + msg + b;
    Say(g_app.buildLog);
}

void CmdBuild() {
    mapcore::Model md;
    std::string err;
    const double t0 = Now();
    bool ok = false;
    try {
        ok = mapcore::CompileModel(g_app.doc.map, "u01", mapcore::Options(), md, err);
    } catch (const std::exception& e) {
        err = e.what();
    }
    char b[300];
    if (ok)
        std::snprintf(b, sizeof(b), "Builds: %d brushes, %d faces drawn, %d collision polygons, %zu culling groups, %.0f KB (%.2f s).", md.brushes, md.faces,
                      md.polys, md.groups.size(), md.blob.size() / 1024.0, Now() - t0);
    else
        std::snprintf(b, sizeof(b), "Does NOT build: %s", err.c_str());
    g_app.buildLog = b;
    Say(b);
}

}  // namespace editor

using namespace editor;

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    SetProcessDPIAware();
    HDC dc = GetDC(nullptr);
    g_scale = std::max(1.0f, GetDeviceCaps(dc, LOGPIXELSY) / 96.0f);
    ReleaseDC(nullptr, dc);
    FindGame();
    g_dataDir = g_app.gameDir.empty() ? g_app.selfDir + "editor\\" : g_app.gameDir + "mods\\editor\\";
    if (!g_app.gameDir.empty()) CreateDirectoryA((g_app.gameDir + "mods").c_str(), nullptr);
    CreateDirectoryA(g_dataDir.c_str(), nullptr);
    CreateDirectoryA((g_dataDir + "autosave").c_str(), nullptr);
    g_ini = g_dataDir + "editor.ini";
    g_logPath = g_dataDir + "editor.log";
    g_log = std::fopen(g_logPath.c_str(), "w");
    Log("PTLE Map Editor %s; game %s; data %s", PTLEFIX_VERSION, g_app.gameDir.empty() ? "(not found)" : g_app.gameDir.c_str(), g_dataDir.c_str());
    SetUnhandledExceptionFilter(Crashed);
    LoadSettings();
    CheckRecovery();

    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = "ptleMapEditor";
    wc.hIcon = static_cast<HICON>(LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    RegisterClassExA(&wc);
    RECT work;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    const int w = std::min(static_cast<int>(1500 * g_scale), static_cast<int>(work.right - work.left));
    const int h = std::min(static_cast<int>(920 * g_scale), static_cast<int>(work.bottom - work.top));
    g_hwnd = CreateWindowA(wc.lpszClassName, "PTLE Map Editor", WS_OVERLAPPEDWINDOW, work.left + (work.right - work.left - w) / 2,
                           work.top + (work.bottom - work.top - h) / 2, w, h, nullptr, nullptr, inst, nullptr);
    if (!CreateDevice()) {
        MessageBoxA(g_hwnd, "Direct3D 9 could not be initialised.", "PTLE Map Editor", MB_ICONERROR);
        return 1;
    }
    ShowWindow(g_hwnd, show == SW_SHOWDEFAULT || show == SW_SHOWNORMAL ? SW_SHOWMAXIMIZED : show);
    UpdateWindow(g_hwnd);
    DragAcceptFiles(g_hwnd, TRUE);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    theme::LoadFonts();
    theme::Apply(theme::Dark, g_scale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX9_Init(g_dev);
    Views3DSetDevice(g_dev);

    // what to open: a file given on the command line, else the last one, else an empty room
    bool opened = false;
    for (int i = 1; i < __argc; ++i) {
        if (!std::strcmp(__argv[i], "--script") && i + 1 < __argc) {
            if (FILE* f = std::fopen(__argv[++i], "r")) {
                char line[600];
                while (std::fgets(line, sizeof(line), f)) {
                    std::string l = line;
                    while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
                    if (!l.empty()) g_script.push_back(l);
                }
                std::fclose(f);
            }
            g_recovery.clear();  // a script runs unattended
        } else if (__argv[i][0] != '-') {
            opened = OpenFile(__argv[i]);
        }
    }
    if (!opened) {
        g_app.doc.New(EmptyRoom());
        FrameAll();
        Say(g_app.gameDir.empty() ? "a new map. The game was not found: Run in the game is off." : "a new map: an empty room. File > Open, or Open a game map slot.");
    }

    while (!g_quit) {
        MSG msg;
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
            if (msg.message == WM_QUIT) g_quit = true;
        }
        if (g_quit) break;
        if (g_resetPending && g_newW && g_newH) {
            g_pp.BackBufferWidth = g_newW, g_pp.BackBufferHeight = g_newH;
            g_resetPending = false;
            ResetDevice();
        }
        // the file watch, autosave, the title
        static double lastWatch = 0;
        if (Now() - lastWatch > 1.5) {
            lastWatch = Now();
            if (!g_app.doc.path.empty() && Exists(g_app.doc.path) && (g_fileTime.dwLowDateTime || g_fileTime.dwHighDateTime) &&
                !SameTime(WriteTime(g_app.doc.path), g_fileTime) && !g_changedOnDisk)
                g_changedOnDisk = true;
            Autosave(false);
            static std::string title;
            const std::string t = Title();
            if (t != title) SetWindowTextA(g_hwnd, (title = t).c_str());
        }
        ImGui_ImplDX9_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        try {
            DrawUi();
            ScriptStep();
        } catch (const std::exception& e) {
            Say(std::string("error: ") + e.what() + " (the map is unchanged where it failed; autosaving)");
            Autosave(true);
        }
        ImGui::EndFrame();
        g_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
        g_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        g_dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(20, 22, 26), 1.0f, 0);
        if (SUCCEEDED(g_dev->BeginScene())) {
            ImGui::Render();
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            g_dev->EndScene();
        }
        if (!g_shotPath.empty()) {
            SaveShot(g_shotPath);
            Log("shot %s", g_shotPath.c_str());
            g_shotPath.clear();
        }
        const HRESULT hr = g_dev->Present(nullptr, nullptr, nullptr, nullptr);
        if (hr == D3DERR_DEVICELOST && g_dev->TestCooperativeLevel() == D3DERR_DEVICENOTRESET) ResetDevice();
    }
    SaveSettings();
    if (g_app.doc.dirty) Autosave(true);
    DeleteFileA(g_lock.c_str());  // a clean exit
    Log("closed");
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    Views3DDeviceLost();
    g_dev->Release();
    g_d3d->Release();
    DestroyWindow(g_hwnd);
    if (g_log) std::fclose(g_log);
    return 0;
}
