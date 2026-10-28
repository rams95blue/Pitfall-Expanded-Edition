// PTLE Setup.exe: installs the Expanded Edition as the player has it, from the payload folder next
// to it (payload\setup.ini and the archives it names; tools/release/make_installer.py writes them).
//
// Components are .zip archives (zip64, stored or deflated) extracted into the install folder:
// the game with the mod, the upscaled voices and sound effects, and an Archive folder with the
// other builds kept as they are (the Wii disc, the Xbox prototype). An "action" component runs the
// launcher's imports over that archive after the files are in (the Wii's music and fixes, the Xbox
// prototype's textures, title and levels). Every file written is listed in install.log; the copy of
// this exe left as Uninstall.exe removes exactly those (Windows' Apps list runs it too).
#include <d3d9.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../third_party/imgui/backends/imgui_impl_dx9.h"
#include "../../third_party/imgui/backends/imgui_impl_win32.h"
#include "../../third_party/imgui/imgui.h"
#include "../ui/theme.h"
#include "zip64.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

HWND g_hwnd = nullptr;
IDirect3D9* g_d3d = nullptr;
IDirect3DDevice9* g_dev = nullptr;
D3DPRESENT_PARAMETERS g_pp = {};
bool g_resetPending = false, g_quit = false;
UINT g_newW = 0, g_newH = 0;
float g_scale = 1.0f;

const char* kRegKey = "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PitfallExpandedEdition";

struct Component {
    std::string id, name, desc, archive, target;
    std::vector<std::string> actions;  // command lines run after the files are in ({dir}: the install folder)
    uint64_t size = 0;
    bool required = false, on = true, present = false;
};

IDirect3DTexture9* g_banner = nullptr;
int g_bannerW = 0, g_bannerH = 0;
std::string g_self, g_selfDir, g_payload;  // payload\ (trailing backslash)
std::string g_title = "PITFALL: The Lost Expedition - Expanded Edition", g_version;
std::vector<Component> g_comps;
char g_dir[MAX_PATH] = "C:\\Games\\Pitfall The Lost Expedition";
bool g_desktop = true, g_startMenu = true, g_launch = true;
int g_page = 0;  // 0 welcome, 1 folder + components, 2 installing, 3 done
bool g_uninstall = false;
bool g_wipeAll = false;

// worker state
std::atomic<int> g_running{0};
std::atomic<bool> g_cancel{false};
CRITICAL_SECTION g_cs;
std::string g_status, g_error, g_current;
uint64_t g_total = 0, g_doneBytes = 0;

void SetStatus(const std::string& s) {
    EnterCriticalSection(&g_cs);
    g_status = s;
    LeaveCriticalSection(&g_cs);
}

bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
std::string Dir(const std::string& p) { return p.substr(0, p.find_last_of("\\/") + 1); }
std::string WithSlash(std::string d) {
    if (!d.empty() && d.back() != '\\' && d.back() != '/') d += '\\';
    return d;
}
void MakeDirs(const std::string& path) {  // every folder of `path` (a file path or a folder ending in '\')
    for (size_t i = path.find('\\', 3); i != std::string::npos; i = path.find('\\', i + 1)) CreateDirectoryA(path.substr(0, i).c_str(), nullptr);
}
std::string Ini(const char* sec, const char* key, const char* def = "") {
    char b[2048];
    GetPrivateProfileStringA(sec, key, def, b, sizeof(b), (g_payload + "setup.ini").c_str());
    return b;
}
std::string Size(uint64_t b) {
    char s[32];
    if (b >= (1ull << 30)) std::snprintf(s, sizeof(s), "%.1f GB", b / 1073741824.0);
    else std::snprintf(s, sizeof(s), "%.0f MB", b / 1048576.0);
    return s;
}

void LoadPayload() {
    g_payload = g_selfDir + "payload\\";
    g_title = Ini("setup", "title", g_title.c_str());
    g_version = Ini("setup", "version");
    const std::string def = Ini("setup", "default_dir");
    if (!def.empty()) lstrcpynA(g_dir, def.c_str(), MAX_PATH);
    for (int i = 1; i < 32; ++i) {
        char sec[16];
        std::snprintf(sec, sizeof(sec), "c%d", i);
        Component c;
        c.id = sec;
        c.name = Ini(sec, "name");
        if (c.name.empty()) continue;
        c.desc = Ini(sec, "desc");
        c.archive = Ini(sec, "archive");
        c.target = Ini(sec, "target");
        for (int k = 1; k <= 9; ++k) {
            char key[16];
            std::snprintf(key, sizeof(key), k == 1 ? "action" : "action%d", k);
            const std::string a = Ini(sec, key);
            if (!a.empty()) c.actions.push_back(a);
        }
        c.size = std::strtoull(Ini(sec, "size", "0").c_str(), nullptr, 10);
        c.required = Ini(sec, "required", "0") == "1";
        c.on = c.required || Ini(sec, "default", "1") == "1";
        c.present = c.archive.empty() || Exists(g_payload + c.archive);
        if (!c.present) c.on = false;
        g_comps.push_back(c);
    }
}

// the payload's art (banner.png / .jpg / .bmp, any size; the builder writes the game's own banner)
void LoadBanner() {
    IWICImagingFactory* f = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, reinterpret_cast<void**>(&f)))) return;
    for (const char* n : {"banner.png", "banner.jpg", "banner.bmp"}) {
        wchar_t w[MAX_PATH];
        MultiByteToWideChar(CP_ACP, 0, (g_payload + n).c_str(), -1, w, MAX_PATH);
        IWICBitmapDecoder* d = nullptr;
        if (FAILED(f->CreateDecoderFromFilename(w, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &d))) continue;
        IWICBitmapFrameDecode* fr = nullptr;
        IWICFormatConverter* cv = nullptr;
        UINT bw = 0, bh = 0;
        if (SUCCEEDED(d->GetFrame(0, &fr)) && SUCCEEDED(f->CreateFormatConverter(&cv)) &&
            SUCCEEDED(cv->Initialize(fr, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(cv->GetSize(&bw, &bh)) && bw && bh && bw <= 4096 && bh <= 4096 &&
            SUCCEEDED(g_dev->CreateTexture(bw, bh, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_banner, nullptr))) {
            D3DLOCKED_RECT lr;
            if (SUCCEEDED(g_banner->LockRect(0, &lr, nullptr, 0))) {
                cv->CopyPixels(nullptr, static_cast<UINT>(lr.Pitch), static_cast<UINT>(lr.Pitch) * bh, static_cast<BYTE*>(lr.pBits));
                g_banner->UnlockRect(0);
                g_bannerW = static_cast<int>(bw), g_bannerH = static_cast<int>(bh);
            }
        }
        if (cv) cv->Release();
        if (fr) fr->Release();
        d->Release();
        if (g_banner) break;
    }
    f->Release();
}

// ---------------------------------------------------------------- shortcuts and registry
bool Shortcut(const std::string& lnk, const std::string& target, const std::string& args, const std::string& workDir, const std::string& desc) {
    IShellLinkA* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkA, reinterpret_cast<void**>(&sl)))) return false;
    sl->SetPath(target.c_str());
    sl->SetArguments(args.c_str());
    sl->SetWorkingDirectory(workDir.c_str());
    sl->SetDescription(desc.c_str());
    IPersistFile* pf = nullptr;
    bool ok = false;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pf)))) {
        wchar_t w[MAX_PATH];
        MultiByteToWideChar(CP_ACP, 0, lnk.c_str(), -1, w, MAX_PATH);
        ok = SUCCEEDED(pf->Save(w, TRUE));
        pf->Release();
    }
    sl->Release();
    return ok;
}
std::string Folder(int csidl) {
    char p[MAX_PATH] = "";
    SHGetFolderPathA(nullptr, csidl, nullptr, 0, p);
    return WithSlash(p);
}
const char* kMenuFolder = "Pitfall The Lost Expedition - Expanded Edition";

void RegSet(HKEY k, const char* name, const std::string& v) { RegSetValueExA(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), static_cast<DWORD>(v.size() + 1)); }

// ---------------------------------------------------------------- install
DWORD WINAPI InstallWorker(void*) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::string dir = WithSlash(g_dir);
    MakeDirs(dir);
    std::string log;
    {  // an earlier install's list: kept, so the uninstaller still knows those files
        HANDLE f = CreateFileA((dir + "install.log").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            const DWORD n = GetFileSize(f, nullptr);
            log.resize(n);
            DWORD got = 0;
            ReadFile(f, &log[0], n, &got, nullptr);
            log.resize(got);
            CloseHandle(f);
        }
    }
    auto note = [&](const std::string& rel) {
        if (log.find(rel + "\r\n") == std::string::npos) log += rel + "\r\n";
    };
    g_total = 0;
    for (const Component& c : g_comps)
        if (c.on && !c.archive.empty()) g_total += c.size;
    g_doneBytes = 0;
    std::string err;
    for (const Component& c : g_comps) {
        if (!c.on || c.archive.empty() || g_cancel) continue;
        zip64::Archive a;
        if (!a.Open(g_payload + c.archive, err)) break;
        const std::string tgt = c.target.empty() ? "" : WithSlash(c.target);
        for (size_t i = 0; i < a.entries.size() && !g_cancel; ++i) {
            const zip64::Entry& e = a.entries[i];
            const std::string rel = tgt + e.name;
            if (e.dir) {
                MakeDirs(dir + rel);
                continue;
            }
            EnterCriticalSection(&g_cs);
            g_current = c.name + ": " + e.name;
            LeaveCriticalSection(&g_cs);
            MakeDirs(dir + rel);
            const uint64_t base = g_doneBytes;
            SetFileAttributesA((dir + rel).c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!a.Extract(e, dir + rel, [&](uint64_t n) { g_doneBytes = base + n; return !g_cancel.load(); }, err)) break;
            g_doneBytes = base + e.size;
            note(rel);
        }
        if (!err.empty()) break;
    }
    if (g_cancel && err.empty()) err = "cancelled";
    // the uninstaller, its registry entry and the shortcuts
    if (err.empty()) {
        SetStatus("Shortcuts and the uninstaller...");
        CopyFileA(g_self.c_str(), (dir + "Uninstall.exe").c_str(), FALSE);
        note("Uninstall.exe");
        const std::string launcher = dir + "Game\\PTLE Launcher.exe";
        const std::string game = dir + "Game\\PITFALL The Lost Expedition.exe";
        if (g_startMenu) {
            const std::string m = Folder(CSIDL_PROGRAMS) + kMenuFolder + "\\";
            CreateDirectoryA(m.c_str(), nullptr);
            Shortcut(m + "Pitfall - Expanded Edition (launcher).lnk", launcher, "", dir + "Game", "Settings, mods and Play");
            Shortcut(m + "Pitfall - The Lost Expedition.lnk", game, "", dir + "Game", "Play");
            Shortcut(m + "Uninstall.lnk", dir + "Uninstall.exe", "", dir, "Remove the game");
            if (Exists(dir + "Expanded Edition Manual.pdf"))
                Shortcut(m + "Manual.lnk", dir + "Expanded Edition Manual.pdf", "", dir, "What the Expanded Edition adds and how to use it");
        }
        if (g_desktop) Shortcut(Folder(CSIDL_DESKTOPDIRECTORY) + "Pitfall - Expanded Edition.lnk", launcher, "", dir + "Game", "Settings, mods and Play");
        HKEY k;
        if (RegCreateKeyExA(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
            RegSet(k, "DisplayName", g_title);
            RegSet(k, "DisplayVersion", g_version);
            RegSet(k, "Publisher", "Pitfall Expanded Edition (fan project)");
            RegSet(k, "InstallLocation", dir);
            RegSet(k, "DisplayIcon", launcher);
            RegSet(k, "UninstallString", "\"" + dir + "Uninstall.exe\"");
            DWORD kb = static_cast<DWORD>(g_total / 1024), one = 1;
            RegSetValueExA(k, "EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&kb), 4);
            RegSetValueExA(k, "NoModify", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), 4);
            RegSetValueExA(k, "NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), 4);
            RegCloseKey(k);
        }
    }
    {
        HANDLE f = CreateFileA((dir + "install.log").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(f, log.data(), static_cast<DWORD>(log.size()), &w, nullptr);
            CloseHandle(f);
        }
    }
    // actions: the launcher's imports over the archived builds
    if (err.empty())
        for (const Component& c : g_comps) {
            if (!c.on || c.actions.empty() || g_cancel) continue;
            for (size_t ai = 0; ai < c.actions.size() && !g_cancel; ++ai) {
                SetStatus(c.name + " (" + std::to_string(ai + 1) + " / " + std::to_string(c.actions.size()) + ")...");
                std::string cmd = c.actions[ai];
                for (size_t at; (at = cmd.find("{dir}")) != std::string::npos;) cmd.replace(at, 5, dir.substr(0, dir.size() - 1));
                STARTUPINFOA si = {};
                si.cb = sizeof(si);
                PROCESS_INFORMATION pi = {};
                std::vector<char> line(cmd.begin(), cmd.end());
                line.push_back(0);
                if (CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, (dir + "Game").c_str(), &si, &pi)) {
                    WaitForSingleObject(pi.hProcess, INFINITE);
                    CloseHandle(pi.hProcess);
                    CloseHandle(pi.hThread);
                }
            }
        }
    EnterCriticalSection(&g_cs);
    g_error = err;
    g_status = err.empty() ? "Installed." : "Stopped: " + err;
    LeaveCriticalSection(&g_cs);
    g_running = 0;
    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------- uninstall
DWORD WINAPI UninstallWorker(void*) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::string dir = WithSlash(g_dir);
    std::vector<std::string> files;
    HANDLE f = CreateFileA((dir + "install.log").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        std::string log;
        log.resize(GetFileSize(f, nullptr));
        DWORD got = 0;
        ReadFile(f, &log[0], static_cast<DWORD>(log.size()), &got, nullptr);
        CloseHandle(f);
        size_t p = 0;
        for (size_t e; (e = log.find("\r\n", p)) != std::string::npos; p = e + 2)
            if (e > p) files.push_back(log.substr(p, e - p));
    }
    size_t n = 0;
    std::vector<std::string> dirs;
    for (const std::string& rel : files) {
        if (rel.find("..") != std::string::npos || rel.find(':') != std::string::npos) continue;
        if (_stricmp(rel.c_str(), "Uninstall.exe") == 0) continue;
        SetFileAttributesA((dir + rel).c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileA((dir + rel).c_str())) ++n;
        for (size_t s = rel.find_last_of('\\'); s != std::string::npos && s > 0; s = rel.find_last_of('\\', s - 1)) dirs.push_back(rel.substr(0, s));
        if (n % 100 == 0) SetStatus("Removing " + std::to_string(n) + " / " + std::to_string(files.size()) + "...");
    }
    if (g_wipeAll) {  // everything else too: saves, settings, mods added later, exports
        SHFILEOPSTRUCTA op = {};
        std::string from = dir + "Game";
        from.push_back(0);
        from.push_back(0);
        op.wFunc = FO_DELETE;
        op.pFrom = from.c_str();
        op.fFlags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
        SHFileOperationA(&op);
        std::string from2 = dir + "Archive";
        from2.push_back(0);
        from2.push_back(0);
        op.pFrom = from2.c_str();
        SHFileOperationA(&op);
    }
    std::sort(dirs.begin(), dirs.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    for (const std::string& d : dirs) RemoveDirectoryA((dir + d).c_str());  // only the empty ones go
    DeleteFileA((dir + "install.log").c_str());
    const std::string m = Folder(CSIDL_PROGRAMS) + kMenuFolder + "\\";
    DeleteFileA((m + "Pitfall - Expanded Edition (launcher).lnk").c_str());
    DeleteFileA((m + "Pitfall - The Lost Expedition.lnk").c_str());
    DeleteFileA((m + "Uninstall.lnk").c_str());
    DeleteFileA((m + "Manual.lnk").c_str());
    RemoveDirectoryA(m.c_str());
    DeleteFileA((Folder(CSIDL_DESKTOPDIRECTORY) + "Pitfall - Expanded Edition.lnk").c_str());
    RegDeleteKeyA(HKEY_CURRENT_USER, kRegKey);
    EnterCriticalSection(&g_cs);
    g_status = "Removed " + std::to_string(n) + " files." + (g_wipeAll ? "" : " Files made since (saves, settings, your own mods) were left in " + dir);
    LeaveCriticalSection(&g_cs);
    g_running = 0;
    CoUninitialize();
    return 0;
}

// the uninstaller can't delete its own exe while it runs: a short-lived cmd does it after we quit
void DeleteSelfLater(const std::string& dir) {
    std::string cmd = "cmd.exe /c ping -n 3 127.0.0.1 >nul & del /f /q \"" + dir + "Uninstall.exe\" & rmdir \"" + dir.substr(0, dir.size() - 1) + "\"";
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::vector<char> line(cmd.begin(), cmd.end());
    line.push_back(0);
    if (CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, "C:\\", &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
}

// ---------------------------------------------------------------- UI
void Heading(const char* t) {
    ImFont* h = theme::Heading();
    if (h) ImGui::PushFont(h, h->LegacySize * 1.5f);
    ImGui::TextUnformatted(t);
    if (h) ImGui::PopFont();
}

uint64_t FreeSpace(const std::string& dir) {
    std::string d = WithSlash(dir);
    // the deepest existing folder of the path
    while (d.size() > 3 && !Exists(d)) d = Dir(d.substr(0, d.size() - 1));
    ULARGE_INTEGER fr;
    return GetDiskFreeSpaceExA(d.c_str(), &fr, nullptr, nullptr) ? fr.QuadPart : 0;
}

void DrawUi() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    theme::Decorate();
    const float s = g_scale;
    if (g_banner) {
        const float h = std::min(130 * s, static_cast<float>(g_bannerH) * s);
        const float w = std::min(io.DisplaySize.x - 40 * s, h * g_bannerW / g_bannerH);
        ImGui::SetCursorPosX((io.DisplaySize.x - w) * 0.5f);
        ImGui::Image(reinterpret_cast<ImTextureID>(g_banner), ImVec2(w, w * g_bannerH / g_bannerW));
    }
    Heading(g_title.c_str());
    if (!g_version.empty()) ImGui::TextDisabled("%s %s", g_uninstall ? "Uninstall," : "Setup,", g_version.c_str());
    ImGui::Separator();
    const float footer = ImGui::GetFrameHeight() * 1.6f + ImGui::GetStyle().ItemSpacing.y * 2;
    ImGui::BeginChild("page", ImVec2(0, -footer));
    const ImVec2 bsz(150 * s, ImGui::GetFrameHeight() * 1.4f);
    bool next = false, back = false;
    if (g_uninstall) {
        if (g_page == 0) {
            ImGui::TextWrapped("This removes the game installed in:");
            ImGui::TextUnformatted(g_dir);
            ImGui::Spacing();
            ImGui::TextWrapped("Only the files the installer put there are removed. Files made since (your saves, ptlefix.ini, "
                               "screenshots, exports, mods you added) stay, unless you tick:");
            ImGui::Checkbox("Also delete everything else in the Game and Archive folders", &g_wipeAll);
        } else {
            EnterCriticalSection(&g_cs);
            const std::string st = g_status;
            LeaveCriticalSection(&g_cs);
            ImGui::TextWrapped("%s", st.c_str());
        }
    } else if (g_page == 0) {
        static const std::string welcome = Ini("setup", "welcome",
                                               "This installs the game as it was kept: the PC version with the Expanded Edition and its mods and settings.");
        ImGui::TextWrapped("%s", welcome.c_str());
        ImGui::Spacing();
        ImGui::TextWrapped("The game and the other versions are Activision's; this is a personal preservation copy. Keep it to "
                           "yourself. The Expanded Edition is an unofficial fan project.");
        if (g_comps.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "No payload found: payload\\setup.ini must be next to this setup.");
    } else if (g_page == 1) {
        ImGui::TextUnformatted("Install into");
        ImGui::SetNextItemWidth(-110 * s);
        ImGui::InputText("##dir", g_dir, sizeof(g_dir));
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) {
            BROWSEINFOA bi = {};
            bi.hwndOwner = g_hwnd;
            bi.lpszTitle = "Install the game into";
            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            if (PIDLIST_ABSOLUTE id = SHBrowseForFolderA(&bi)) {
                char p[MAX_PATH];
                if (SHGetPathFromIDListA(id, p)) lstrcpynA(g_dir, p, MAX_PATH);
                CoTaskMemFree(id);
            }
        }
        ImGui::TextDisabled("Not under Program Files: the game writes its settings and logs next to itself.");
        ImGui::Spacing();
        ImGui::SeparatorText("What to install");
        uint64_t need = 0;
        for (Component& c : g_comps) {
            ImGui::PushID(c.id.c_str());
            ImGui::BeginDisabled(c.required || !c.present);
            ImGui::Checkbox(c.name.c_str(), &c.on);
            ImGui::EndDisabled();
            if (c.size) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", Size(c.size).c_str());
            }
            if (!c.present) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1, 0.5f, 0.3f, 1), "(not in this payload)");
            }
            if (!c.desc.empty()) {
                ImGui::Indent();
                ImGui::TextWrapped("%s", c.desc.c_str());
                ImGui::Unindent();
            }
            if (c.on) need += c.size;
            ImGui::PopID();
        }
        ImGui::Spacing();
        ImGui::Checkbox("Desktop shortcut", &g_desktop);
        ImGui::SameLine();
        ImGui::Checkbox("Start menu shortcuts", &g_startMenu);
        const uint64_t fr = FreeSpace(g_dir);
        ImGui::Text("Needs %s; %s free there.", Size(need).c_str(), Size(fr).c_str());
        if (fr && fr < need + (256ull << 20)) ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "Not enough space on that drive.");
    } else if (g_page == 2 || g_page == 3) {
        EnterCriticalSection(&g_cs);
        const std::string st = g_status, cur = g_current, err = g_error;
        LeaveCriticalSection(&g_cs);
        const float frac = g_total ? static_cast<float>(static_cast<double>(g_doneBytes) / g_total) : 0.0f;
        ImGui::ProgressBar(g_page == 3 ? 1.0f : frac, ImVec2(-1, 0), (Size(g_doneBytes) + " / " + Size(g_total)).c_str());
        ImGui::TextWrapped("%s", g_running ? (st.empty() ? cur.c_str() : st.c_str()) : st.c_str());
        if (g_running && !st.empty() && !cur.empty()) ImGui::TextDisabled("%s", cur.c_str());
        if (g_page == 3 && err.empty()) {
            ImGui::Spacing();
            ImGui::TextWrapped("The game is in %s\\Game. Start it with the launcher (PTLE Launcher.exe): settings, mods, the map "
                               "editor and Play. The other versions are kept in %s\\Archive.",
                               g_dir, g_dir);
            ImGui::Checkbox("Open the launcher now", &g_launch);
            if (Exists(WithSlash(g_dir) + "Expanded Edition Manual.pdf")) {
                ImGui::SameLine();
                if (ImGui::Button("Open the manual"))
                    ShellExecuteA(nullptr, "open", (WithSlash(g_dir) + "Expanded Edition Manual.pdf").c_str(), nullptr, g_dir, SW_SHOWNORMAL);
            }
        }
    }
    ImGui::EndChild();
    ImGui::Separator();
    // footer
    if (g_uninstall) {
        if (g_page == 0) {
            if (ImGui::Button("Uninstall", bsz)) {
                g_page = 1;
                g_running = 1;
                SetStatus("Removing...");
                if (HANDLE t = CreateThread(nullptr, 0, UninstallWorker, nullptr, 0, nullptr)) CloseHandle(t);
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", bsz)) g_quit = true;
        } else if (!g_running && ImGui::Button("Close", bsz)) {
            DeleteSelfLater(WithSlash(g_dir));
            g_quit = true;
        }
    } else {
        if (g_page == 0 || g_page == 1) {
            if (g_page == 1 && ImGui::Button("Back", bsz)) back = true;
            if (g_page == 1) ImGui::SameLine();
            ImGui::BeginDisabled(g_comps.empty());
            if (ImGui::Button(g_page == 1 ? "Install" : "Next", bsz)) next = true;
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Cancel", bsz)) g_quit = true;
        } else if (g_page == 2) {
            if (ImGui::Button("Stop", bsz)) g_cancel = true;
            if (!g_running) g_page = 3;
        } else {
            if (ImGui::Button("Finish", bsz)) {
                if (g_launch && g_error.empty()) {
                    const std::string game = WithSlash(g_dir) + "Game\\";
                    ShellExecuteA(nullptr, "open", (game + "PTLE Launcher.exe").c_str(), nullptr, game.c_str(), SW_SHOWNORMAL);
                }
                g_quit = true;
            }
        }
        if (back) g_page = 0;
        if (next) {
            if (g_page == 0) {
                g_page = 1;
            } else {
                g_page = 2;
                g_cancel = false;
                g_running = 1;
                SetStatus("");
                if (HANDLE t = CreateThread(nullptr, 0, InstallWorker, nullptr, 0, nullptr)) CloseHandle(t);
            }
        }
    }
    ImGui::End();
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
        case WM_SIZE:
            if (w != SIZE_MINIMIZED) g_newW = LOWORD(l), g_newH = HIWORD(l), g_resetPending = true;
            return 0;
        case WM_CLOSE:
            if (g_running) return 0;  // finish or stop first
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcA(h, m, w, l);
}

void ResetDevice() {
    ImGui_ImplDX9_InvalidateDeviceObjects();
    if (g_dev->Reset(&g_pp) == D3DERR_INVALIDCALL) return;
    ImGui_ImplDX9_CreateDeviceObjects();
}

// "--install <dir> [--no-shortcuts]": no window (tests, scripted installs); everything on
int Unattended(const char* dir, bool shortcuts) {
    lstrcpynA(g_dir, dir, MAX_PATH);
    g_desktop = g_startMenu = shortcuts;
    g_running = 1;
    InstallWorker(nullptr);
    std::printf("%s\n", g_status.c_str());
    return g_error.empty() ? 0 : 1;
}

}  // namespace

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    SetProcessDPIAware();
    InitializeCriticalSection(&g_cs);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HDC dc = GetDC(nullptr);
    g_scale = std::max(1.0f, GetDeviceCaps(dc, LOGPIXELSY) / 96.0f);
    ReleaseDC(nullptr, dc);
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    g_self = self;
    g_selfDir = Dir(g_self);
    // the uninstaller: this exe as Uninstall.exe in the install folder, with install.log beside it
    const std::string base = g_self.substr(g_selfDir.size());
    if (strstr(GetCommandLineA(), "--uninstall") || (_stricmp(base.c_str(), "Uninstall.exe") == 0 && Exists(g_selfDir + "install.log"))) {
        g_uninstall = true;
        lstrcpynA(g_dir, g_selfDir.substr(0, g_selfDir.size() - 1).c_str(), MAX_PATH);
        HKEY k;
        if (RegOpenKeyExA(HKEY_CURRENT_USER, kRegKey, 0, KEY_READ, &k) == ERROR_SUCCESS) {
            char v[256];
            DWORD n = sizeof(v);
            if (RegQueryValueExA(k, "DisplayVersion", nullptr, nullptr, reinterpret_cast<BYTE*>(v), &n) == ERROR_SUCCESS) g_version = v;
            RegCloseKey(k);
        }
    } else {
        LoadPayload();
        if (const char* a = strstr(GetCommandLineA(), "--install ")) {
            std::string d = a + 10;
            if (!d.empty() && d[0] == '"') d = d.substr(1, d.find('"', 1) - 1);
            else d = d.substr(0, d.find(" --"));
            return Unattended(d.c_str(), !strstr(GetCommandLineA(), "--no-shortcuts"));
        }
    }

    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = "ptleSetup";
    wc.hIcon = static_cast<HICON>(LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    wc.hIconSm = static_cast<HICON>(LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    RegisterClassExA(&wc);
    const DWORD style = WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX;
    RECT r = {0, 0, static_cast<LONG>(720 * g_scale), static_cast<LONG>(560 * g_scale)};
    AdjustWindowRect(&r, style, FALSE);
    const int w = r.right - r.left, h = r.bottom - r.top;
    RECT work;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    g_hwnd = CreateWindowA(wc.lpszClassName, (g_uninstall ? "Uninstall - " + g_title : "Setup - " + g_title).c_str(), style,
                           work.left + std::max(0L, (work.right - work.left - w) / 2), work.top + std::max(0L, (work.bottom - work.top - h) / 2), w, h,
                           nullptr, nullptr, inst, nullptr);
    g_d3d = Direct3DCreate9(D3D_SDK_VERSION);
    g_pp.Windowed = TRUE;
    g_pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    g_pp.BackBufferFormat = D3DFMT_UNKNOWN;
    g_pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    if (!g_d3d || FAILED(g_d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_hwnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &g_pp, &g_dev))) {
        MessageBoxA(g_hwnd, "Direct3D 9 could not be initialised.", "Setup", MB_ICONERROR);
        return 1;
    }
    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    theme::LoadFonts();
    theme::Apply(theme::Journal, g_scale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX9_Init(g_dev);
    if (!g_uninstall) LoadBanner();

    // test hook: "--shot <page> <file.bmp>" renders that page and saves the back buffer
    int shotPage = -1, frame = 0;
    std::string shotPath;
    if (__argc >= 4 && strcmp(__argv[1], "--shot") == 0) shotPage = atoi(__argv[2]), shotPath = __argv[3], g_page = shotPage;

    while (!g_quit) {
        MSG msg;
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
            if (msg.message == WM_QUIT) g_quit = true;
        }
        if (g_quit) break;
        if (g_resetPending && g_newW && g_newH) {
            g_pp.BackBufferWidth = g_newW, g_pp.BackBufferHeight = g_newH, g_resetPending = false;
            ResetDevice();
        }
        ImGui_ImplDX9_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawUi();
        ImGui::EndFrame();
        g_dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(19, 23, 19), 1.0f, 0);
        if (SUCCEEDED(g_dev->BeginScene())) {
            ImGui::Render();
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            g_dev->EndScene();
        }
        if (!shotPath.empty() && ++frame == 15) {
            IDirect3DSurface9 *bb = nullptr, *sys = nullptr;
            D3DSURFACE_DESC d;
            g_dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
            bb->GetDesc(&d);
            g_dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr);
            if (SUCCEEDED(g_dev->GetRenderTargetData(bb, sys))) {
                D3DLOCKED_RECT lr;
                sys->LockRect(&lr, nullptr, D3DLOCK_READONLY);
                if (FILE* f = fopen(shotPath.c_str(), "wb")) {
                    BITMAPFILEHEADER fh = {};
                    BITMAPINFOHEADER ih = {};
                    ih.biSize = sizeof(ih), ih.biWidth = static_cast<LONG>(d.Width), ih.biHeight = -static_cast<LONG>(d.Height);
                    ih.biPlanes = 1, ih.biBitCount = 32;
                    fh.bfType = 0x4D42, fh.bfOffBits = sizeof(fh) + sizeof(ih), fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
                    fwrite(&fh, sizeof(fh), 1, f);
                    fwrite(&ih, sizeof(ih), 1, f);
                    for (UINT yy = 0; yy < d.Height; ++yy) fwrite(static_cast<char*>(lr.pBits) + yy * lr.Pitch, 4, d.Width, f);
                    fclose(f);
                }
                sys->UnlockRect();
            }
            if (sys) sys->Release();
            if (bb) bb->Release();
            g_quit = true;
        }
        const HRESULT hr = g_dev->Present(nullptr, nullptr, nullptr, nullptr);
        if (hr == D3DERR_DEVICELOST && g_dev->TestCooperativeLevel() == D3DERR_DEVICENOTRESET) ResetDevice();
    }
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_dev->Release();
    g_d3d->Release();
    DestroyWindow(g_hwnd);
    return 0;
}
