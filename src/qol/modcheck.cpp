// What the installed mods do in this session (see modcheck.h).
#include "modcheck.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/modroots.h"
#include "../ui/menu.h"
#include "imgui.h"

namespace dsmix {
int HiResFound();
int HiResActive();
}
namespace textures {
void Counts(int& available, int& replaced);
}

namespace modcheck {
namespace {

const char* const kKindName[kKinds] = {"Music", "Movies", "Sounds (game's rate)", "Sounds (hi-res)", "Data files", "Resources", "Textures"};
// the Installed list counts files, not how they play
const char* const kFolderName[kKinds] = {"Music", "Movies", "Sounds and voices (data\\Geb\\*.geb)", "Sounds and voices (sounds\\*.wav)", "Data files", "Resources", "Textures"};

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string GameDir() {
    std::string d = ConfigPath();
    return d.substr(0, d.find_last_of("\\/") + 1);
}

// ---------------------------------------------------------------- origins (written by the launcher's import)
std::once_flag g_originsOnce;
std::map<std::string, std::string> g_origins;  // lower game-relative path -> label
void LoadOrigins() {
    const std::string game = GameDir();
    HANDLE f = CreateFileA((game + "mods\\origins.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    std::string s(GetFileSize(f, nullptr), '\0');
    DWORD got = 0;
    if (!s.empty()) ReadFile(f, &s[0], static_cast<DWORD>(s.size()), &got, nullptr);
    CloseHandle(f);
    size_t i = 0;
    while (i < s.size()) {
        size_t e = s.find('\n', i);
        if (e == std::string::npos) e = s.size();
        std::string line = s.substr(i, e - i);
        i = e + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t tab = line.find('\t');
        if (tab != std::string::npos) g_origins[Lower(line.substr(0, tab))] = line.substr(tab + 1);
    }
}
std::string Origin(const std::string& file) {
    std::call_once(g_originsOnce, LoadOrigins);
    const std::string game = Lower(GameDir()), f = Lower(file);
    const std::string rel = f.compare(0, game.size(), game) == 0 ? f.substr(game.size()) : f;
    auto it = g_origins.find(rel);
    return it == g_origins.end() ? "" : it->second;
}
// which mod root a file lives in: "" (not a mod), "loose folders" or "pack <name>"
std::string RootOf(const std::string& file) {
    const std::string f = Lower(file);
    for (const modroots::Root& r : modroots::Roots()) {
        const std::string m = Lower(r.mods), t = Lower(r.textures);
        if (f.compare(0, m.size(), m) == 0 || f.compare(0, t.size(), t) == 0) return r.name.empty() ? "loose folders" : "pack " + r.name;
    }
    return "";
}

// ---------------------------------------------------------------- what was used
struct Use {
    std::string what, file, root, origin;
    DWORD when = 0;
    bool original = false;
};
std::mutex g_mu;
Use g_last[kKinds];
std::set<std::string> g_seen[kKinds];  // distinct replaced items used
int g_uses[kKinds] = {};

// ---------------------------------------------------------------- what is installed
struct RootInv {
    std::string name;  // "" loose
    int n[kKinds] = {};
    std::map<std::string, int> resBySection;
    std::map<std::string, int> origins;  // label -> files
};
std::vector<RootInv> g_inv;
bool g_invDone = false;
std::mutex g_invMu;  // g_inv (the start-up summary thread and the menu)

int CountFiles(const std::string& dir, const char* pattern, RootInv* inv, bool recurse = false) {
    int n = 0;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((dir + pattern).c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            ++n;
            if (inv) {
                const std::string o = Origin(dir + fd.cFileName);
                if (!o.empty()) ++inv->origins[o];
            }
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    if (recurse) {
        f = FindFirstFileA((dir + "*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                const std::string s = fd.cFileName;
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && s != "." && s != "..") n += CountFiles(dir + s + "\\", pattern, inv, true);
            } while (FindNextFileA(f, &fd));
            FindClose(f);
        }
    }
    return n;
}

void Inventory() {
    g_inv.clear();
    for (const modroots::Root& r : modroots::Roots()) {
        RootInv v;
        v.name = r.name;
        v.n[kMusic] = CountFiles(r.mods + "music\\", "*", &v);
        v.n[kMovie] = CountFiles(r.mods + "movies\\", "*", &v);
        v.n[kSound] = CountFiles(r.mods + "sounds\\", "*.wav", &v);
        v.n[kVoice] = CountFiles(r.mods + "data\\Geb\\", "*.geb", &v);
        v.n[kData] = CountFiles(r.mods + "data\\", "*", &v);  // index.ind, .arc (not Geb)
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA((r.mods + "res\\*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                const std::string s = fd.cFileName;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || s == "." || s == "..") continue;
                const int k = CountFiles(r.mods + "res\\" + s + "\\", "*.bin", &v);
                if (k) v.resBySection[s] = k, v.n[kRes] += k;
            } while (FindNextFileA(f, &fd));
            FindClose(f);
        }
        v.n[kTexture] = CountFiles(r.textures, "*.png", &v, true) + CountFiles(r.textures, "*.dds", &v, true);
        g_inv.push_back(v);
    }
    g_invDone = true;
}

std::string Ago(DWORD when) {
    const DWORD s = (GetTickCount() - when) / 1000;
    char b[32];
    if (s < 60) std::snprintf(b, sizeof(b), "%lus ago", static_cast<unsigned long>(s));
    else std::snprintf(b, sizeof(b), "%lum ago", static_cast<unsigned long>(s / 60));
    return b;
}
std::string FileName(const std::string& p) {
    const size_t s = p.find_last_of("\\/");
    return s == std::string::npos ? p : p.substr(s + 1);
}

}  // namespace

void Used(Kind k, const std::string& what, const std::string& file) {
    if (k < 0 || k >= kKinds) return;
    Use u{what, file, RootOf(file), Origin(file), GetTickCount(), false};
    std::lock_guard<std::mutex> l(g_mu);
    g_last[k] = u;
    g_seen[k].insert(Lower(what));
    ++g_uses[k];
}

// for the status panel: per kind with something used, its name and "N used, latest <file>"
std::vector<std::pair<std::string, std::string>> Live() {
    std::vector<std::pair<std::string, std::string>> out;
    std::lock_guard<std::mutex> l(g_mu);
    for (int k = 0; k < kKinds; ++k) {
        const Use& u = g_last[k];
        if (!u.when) continue;
        std::string v;
        if (u.original) v = u.what + ": the game's own";
        else v = std::to_string(g_seen[k].size()) + " used, latest " + FileName(u.file) + (u.root.empty() ? "" : " (" + u.root + ")");
        out.push_back({kKindName[k], v});
    }
    return out;
}

void Original(Kind k, const std::string& what) {
    if (k < 0 || k >= kKinds) return;
    std::lock_guard<std::mutex> l(g_mu);
    g_last[k] = Use{what, "", "", "", GetTickCount(), true};
}

void LogSummary() {
    std::lock_guard<std::mutex> l(g_invMu);
    if (!g_invDone) Inventory();
    for (const RootInv& v : g_inv) {
        std::string s;
        for (int k = 0; k < kKinds; ++k)
            if (v.n[k]) s += (s.empty() ? "" : ", ") + std::to_string(v.n[k]) + " " + Lower(kFolderName[k]);
        if (s.empty()) continue;
        std::string o;
        for (const auto& it : v.origins) o += (o.empty() ? "" : ", ") + it.first + " " + std::to_string(it.second);
        LOG("modcheck: %s: %s%s%s", v.name.empty() ? "loose folders" : ("pack " + v.name).c_str(), s.c_str(), o.empty() ? "" : " | from: ", o.c_str());
    }
}

DWORD WINAPI SummaryThread(void*) {
    Sleep(3000);
    LogSummary();
    return 0;
}

void Install() {
    menu::AddTab("Mods", DrawTab);
    // the inventory once the game runs (a thread: it reads the mod folders)
    HANDLE t = CreateThread(nullptr, 0, SummaryThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

void DrawTab() {
    const float sc = menu::Scale();
    if (!g_cfg.mods) {
        ImGui::TextWrapped("Mods are off ([System] Mods=0): the game uses only its own files.");
        return;
    }
    ImGui::SeparatorText("In use this session");
    ImGui::TextDisabled("What the game has played or loaded from the mods since it started (newest per kind).");
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (ImGui::BeginTable("used", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 170 * sc);
            ImGui::TableSetupColumn("Replacements used");
            ImGui::TableSetupColumn("Latest");
            ImGui::TableHeadersRow();
            for (int k = 0; k < kKinds; ++k) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(kKindName[k]);
                ImGui::TableNextColumn();
                if (k == kSound) {
                    ImGui::Text("%d found, %d playing now", dsmix::HiResFound(), dsmix::HiResActive());
                } else if (k == kTexture) {
                    int avail = 0, rep = 0;
                    textures::Counts(avail, rep);
                    ImGui::Text("%d found, %d drawn", avail, rep);
                } else {
                    ImGui::Text("%d", static_cast<int>(g_seen[k].size()));
                }
                ImGui::TableNextColumn();
                const Use& u = g_last[k];
                if (!u.when) {
                    ImGui::TextDisabled("-");
                } else if (u.original) {
                    ImGui::TextDisabled("%s: the game's own (%s)", u.what.c_str(), Ago(u.when).c_str());
                } else {
                    ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.55f, 1), "%s -> %s", u.what.c_str(), FileName(u.file).c_str());
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", u.file.c_str());
                    ImGui::SameLine();
                    ImGui::TextDisabled("(%s%s%s, %s)", u.root.c_str(), u.origin.empty() ? "" : ", ", u.origin.c_str(), Ago(u.when).c_str());
                }
            }
            ImGui::EndTable();
        }
    }
    menu::Help("Music and Movies show the track or movie playing last: green = a replacement (which file, which mod\n"
               "folder and, for the launcher's imports, where it came from: the Wii version, the Xbox prototype, or\n"
               "the folder it was imported from); grey = the game's own file.\n\n"
               "Sounds: the game keeps every sample, voices and effects alike, as Data\\Geb\\<hash>.geb, so a\n"
               "replacement of either is one kind of file. Sounds (game's rate): .geb files at the original's rate,\n"
               "loaded by the game itself. Sounds (hi-res): files at any other rate (the upscaled 48 kHz ones) and\n"
               "mods\\sounds\\*.wav, played by ptlefix's mixer at their own rate; their row in Installed is the\n"
               "same .geb count, as the game's rate is only known when a sound plays.");

    ImGui::SeparatorText("Installed");
    std::unique_lock<std::mutex> inv(g_invMu, std::try_to_lock);
    if (!inv.owns_lock()) {
        ImGui::TextDisabled("Looking through the mod folders...");
        return;
    }
    if (!g_invDone || ImGui::Button("Look again")) Inventory();
    menu::Help("Counts the files in Game\\mods, Game\\textures\\replace and every mod pack that is switched on (the\n"
               "launcher's Mods tab orders and switches packs). A pack higher in the list wins over the ones below.");
    for (const RootInv& v : g_inv) {
        int total = 0;
        for (int k = 0; k < kKinds; ++k) total += v.n[k];
        const std::string title = v.name.empty() ? "Loose folders (Game\\mods, textures\\replace)" : "Pack: " + v.name;
        if (!total) {
            ImGui::TextDisabled("%s: empty", title.c_str());
            continue;
        }
        if (ImGui::TreeNodeEx(title.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            for (int k = 0; k < kKinds; ++k) {
                if (!v.n[k]) continue;
                if (k == kRes) {
                    std::string s;
                    for (const auto& it : v.resBySection) s += (s.empty() ? "" : ", ") + it.first + " " + std::to_string(it.second);
                    ImGui::BulletText("%s: %d (%s)", kKindName[k], v.n[k], s.c_str());
                } else {
                    ImGui::BulletText("%s: %d", kFolderName[k], v.n[k]);
                }
            }
            for (const auto& it : v.origins) ImGui::BulletText("From %s: %d file(s)", it.first.c_str(), it.second);
            ImGui::TreePop();
        }
    }
}

}  // namespace modcheck
