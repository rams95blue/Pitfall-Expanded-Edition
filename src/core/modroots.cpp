#include "modroots.h"

#include <windows.h>

#include <algorithm>
#include <cctype>

#include "config.h"

namespace modroots {
namespace {
std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool IsDir(const std::string& p) {
    const DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
std::string GameDir() {
    std::string d = ConfigPath();
    return d.substr(0, d.find_last_of("\\/") + 1);
}
}  // namespace

std::vector<Pack> Packs(const std::string& gameDir) {
    std::vector<std::string> folders;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((gameDir + "mods\\packs\\*").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            const std::string n = fd.cFileName;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n != "." && n != "..") folders.push_back(n);
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    std::sort(folders.begin(), folders.end(), [](const std::string& a, const std::string& b) { return Lower(a) < Lower(b); });
    std::vector<Pack> out;
    const std::string list = g_cfg.modPacks;
    size_t i = 0;
    while (i <= list.size()) {
        size_t j = list.find(',', i);
        if (j == std::string::npos) j = list.size();
        std::string item = list.substr(i, j - i);
        i = j + 1;
        while (!item.empty() && item.front() == ' ') item.erase(item.begin());
        while (!item.empty() && item.back() == ' ') item.pop_back();
        Pack p;
        if (!item.empty() && item[0] == '-') p.on = false, item.erase(item.begin());
        if (item.empty()) continue;
        for (auto it = folders.begin(); it != folders.end(); ++it)
            if (Lower(*it) == Lower(item)) {
                p.name = *it;
                folders.erase(it);
                out.push_back(p);
                break;
            }
    }
    for (const std::string& n : folders) out.push_back({n, true});
    return out;
}

std::string Format(const std::vector<Pack>& packs) {
    std::string s;
    for (const Pack& p : packs) {
        if (!s.empty()) s += ",";
        s += (p.on ? "" : "-") + p.name;
    }
    return s;
}

const std::vector<Root>& Roots() {
    static std::vector<Root> roots;
    static bool built = false;
    if (built) return roots;
    built = true;
    const std::string game = GameDir();
    roots.push_back({game + "mods\\", game + "textures\\replace\\", ""});
    for (const Pack& p : Packs(game))
        if (p.on) {
            const std::string d = game + "mods\\packs\\" + p.name + "\\";
            roots.push_back({d, d + "textures\\", p.name});
        }
    return roots;
}

std::string Find(const std::string& rel) {
    for (const Root& r : Roots()) {
        const std::string p = r.mods + rel;
        const DWORD a = GetFileAttributesA(p.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return p;
    }
    return {};
}

bool AnyDir(const std::string& rel) {
    for (const Root& r : Roots())
        if (IsDir(r.mods + rel)) return true;
    return false;
}

}  // namespace modroots
