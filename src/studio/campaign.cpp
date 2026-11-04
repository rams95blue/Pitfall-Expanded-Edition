#include "campaign.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

#include "../game/levellist.h"
#include "../mapcore/compile.h"
#include "../mapcore/mapfile.h"
#include "archive.h"
#include "leveldoc.h"
#include "mapbuild.h"

namespace studio {
namespace {

const int kMax = 16;  // camp01..camp16 ("c01".. are the game's own levels) (ptlefix gives the game a level description for each: mapedit.cpp)

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string Ini(const std::string& file, const char* key) {
    char b[1024] = "";
    GetPrivateProfileStringA("Campaign", key, "", b, sizeof(b), file.c_str());
    return b;
}
std::vector<std::string> Split(const std::string& s) {
    std::vector<std::string> v;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(',', i);
        if (j == std::string::npos) j = s.size();
        std::string t = s.substr(i, j - i);
        while (!t.empty() && t.front() == ' ') t.erase(t.begin());
        while (!t.empty() && t.back() == ' ') t.pop_back();
        if (!t.empty()) v.push_back(t);
        i = j + 1;
    }
    return v;
}
std::string Slot(int i) {
    char b[12];
    std::snprintf(b, sizeof(b), "camp%02d", i + 1);
    return b;
}
std::string PackDir(const std::string& game) { return game + "mods\\packs\\Campaign\\"; }

// a game level name the exits may name directly
bool GameLevel(const std::string& n) {
    const std::string l = Lower(n);
    if (l == "box" || l == "gym" || l == "ptfextended") return true;
    if (l.size() == 3 && l[0] == 'u' && std::isdigit(static_cast<unsigned char>(l[1])) && std::isdigit(static_cast<unsigned char>(l[2]))) return true;
    for (int i = 0; i < levels::kKnownCount; ++i)
        if (Lower(levels::kKnown[i]) == l) return true;
    for (int i = 0; i < levels::kUnusedCount; ++i)
        if (Lower(levels::kUnused[i]) == l) return true;
    return false;
}

int IndexOf(const Campaign& c, const std::string& stem) {
    for (size_t i = 0; i < c.maps.size(); ++i)
        if (Lower(c.maps[i]) == Lower(stem)) return static_cast<int>(i);
    return -1;
}

void Box(std::string& s, double x0, double y0, double z0, double x1, double y1, double z1, const char* mat) {
    char b[1200];
    std::snprintf(b, sizeof(b),
                  "{\n( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
                  "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1\n}\n",
                  x0, y0, z0, x0, y0 - 1, z0, x0, y0, z0 - 1, mat, x0, y0, z0, x0 + 1, y0, z0, x0, y0, z0 - 1, mat, x0, y0, z0, x0 + 1, y0, z0, x0,
                  y0 + 1, z0, mat, x1, y1, z1, x1, y1 + 1, z1, x1, y1, z1 - 1, mat, x1, y1, z1, x1 - 1, y1, z1, x1, y1, z1 - 1, mat, x1, y1, z1, x1 + 1,
                  y1, z1, x1, y1 - 1, z1, mat);
    s += b;
}

// a walled room 80 ft square, an exit gate at its far end (+y) to `to` (arriving at `toSpawn`
// there), its own arrival point `here` in front of its near wall, and a light
std::string Room(const char* floor, const char* wall, const char* to, const char* toSpawn, const char* here) {
    std::string s = "// a campaign room (made by the launcher: Campaigns > New)\n{\n\"classname\" \"worldspawn\"\n\"mapversion\" \"220\"\n"
                    "\"_ambient\" \"90 90 95\"\n";
    Box(s, -480, -480, -32, 480, 480, 0, floor);
    Box(s, -480, -480, 0, 480, -448, 192, wall);
    Box(s, -480, 448, 0, -64, 480, 192, wall);
    Box(s, 64, 448, 0, 480, 480, 192, wall);
    Box(s, -64, 448, 128, 64, 480, 192, wall);  // the gate's lintel
    Box(s, -480, -448, 0, -448, 448, 192, wall);
    Box(s, 448, -448, 0, 480, 448, 192, wall);
    Box(s, -64, 480, -32, 64, 640, 0, floor);  // the step past the gate
    s += "}\n";
    s += "{\n\"classname\" \"trigger_changelevel\"\n\"map\" \"" + std::string(to) + "\"\n\"spawn\" \"" + toSpawn + "\"\n";
    Box(s, -64, 512, 0, 64, 640, 128, "trigger");
    s += "}\n{\n\"classname\" \"info_player_start\"\n\"origin\" \"0 -320 24\"\n\"angle\" \"90\"\n}\n";
    s += "{\n\"classname\" \"info_teleport_destination\"\n\"targetname\" \"" + std::string(here) + "\"\n\"origin\" \"0 -320 4\"\n\"angle\" \"90\"\n}\n";
    s += "{\n\"classname\" \"light\"\n\"origin\" \"0 0 160\"\n\"light\" \"255 240 220 900\"\n}\n";
    return s;
}

}  // namespace

std::vector<Campaign> Campaigns(const std::string& game) {
    std::vector<Campaign> out;
    const std::string root = game + "mods\\campaigns\\";
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((root + "*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return out;
    do {
        const std::string n = fd.cFileName;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n == "." || n == "..") continue;
        Campaign c;
        c.dir = root + n + "\\", c.name = n;
        const std::string ini = c.dir + "campaign.ini";
        c.title = Ini(ini, "Title");
        if (c.title.empty()) c.title = n;
        c.description = Ini(ini, "Description");
        c.start = Ini(ini, "Start");
        std::vector<std::string> files;
        WIN32_FIND_DATAA md;
        HANDLE g = FindFirstFileA((c.dir + "*.map").c_str(), &md);
        if (g != INVALID_HANDLE_VALUE) {
            do {
                std::string s = md.cFileName;
                files.push_back(s.substr(0, s.size() - 4));
            } while (FindNextFileA(g, &md));
            FindClose(g);
        }
        std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) { return Lower(a) < Lower(b); });
        for (const std::string& m : Split(Ini(ini, "Maps")))
            if (std::any_of(files.begin(), files.end(), [&](const std::string& x) { return Lower(x) == Lower(m); })) c.maps.push_back(m);
        for (const std::string& m : files)
            if (IndexOf(c, m) < 0) c.maps.push_back(m);
        if (c.start.empty() && !c.maps.empty()) c.start = c.maps[0];
        const int si = IndexOf(c, c.start);
        if (si > 0) std::rotate(c.maps.begin(), c.maps.begin() + si, c.maps.begin() + si + 1);  // the start first
        out.push_back(std::move(c));
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    std::sort(out.begin(), out.end(), [](const Campaign& a, const Campaign& b) { return Lower(a.title) < Lower(b.title); });
    return out;
}

std::vector<std::string> CheckCampaign(const Campaign& c, int* problems) {
    std::vector<std::string> out;
    int bad = 0;
    auto problem = [&](const std::string& s) { out.push_back("! " + s), ++bad; };
    if (c.maps.empty()) problem("no maps (.map files) in " + c.dir);
    if (IndexOf(c, c.start) < 0 && !c.maps.empty()) problem("Start=" + c.start + " isn't one of its maps");
    if (static_cast<int>(c.maps.size()) > kMax) problem(std::to_string(c.maps.size()) + " maps: only the first " + std::to_string(kMax) + " are played");
    std::map<std::string, std::set<std::string>> spawnsOf;  // map -> arrival points
    std::vector<std::vector<mapcore::Exit>> exitsOf(c.maps.size());
    std::vector<int> brushes(c.maps.size(), 0);
    for (size_t i = 0; i < c.maps.size(); ++i) {
        mapcore::Map m;
        std::string err;
        if (!mapcore::Load(c.dir + c.maps[i] + ".map", m, err)) {
            problem(c.maps[i] + ": " + err);
            continue;
        }
        std::vector<mapcore::Spawn> sp;
        mapcore::ExitsOf(m, mapcore::Options(), exitsOf[i], sp);
        for (const auto& s : sp) spawnsOf[Lower(c.maps[i])].insert(Lower(s.name));
        for (const auto& e : m.ents) brushes[i] += static_cast<int>(e.brushes.size());
        if (!m.Find("info_player_start")) problem(c.maps[i] + ": no info_player_start (where Harry starts when the map is loaded directly)");
    }
    std::set<std::string> reached = {Lower(c.start)};
    for (size_t i = 0; i < c.maps.size(); ++i) {
        std::string line = (i == 0 ? "[start] " : "") + c.maps[i] + " (" + std::to_string(brushes[i]) + " brushes)";
        if (exitsOf[i].empty()) line += ": no exits";
        out.push_back(line);
        for (const mapcore::Exit& x : exitsOf[i]) {
            const int t = IndexOf(c, x.map);
            std::string l = "    exit -> " + x.map + (x.spawn.empty() ? "" : " at " + x.spawn);
            if (t >= 0) {
                reached.insert(Lower(x.map));
                if (!x.spawn.empty() && !spawnsOf[Lower(x.map)].count(Lower(x.spawn))) {
                    problem(c.maps[i] + ": its exit to " + x.map + " names the arrival point " + x.spawn + ", which " + x.map + " hasn't");
                    continue;
                }
            } else if (GameLevel(x.map)) {
                l += "  (a level outside the campaign)";
            } else {
                problem(c.maps[i] + ": its exit goes to " + x.map + ", which is neither a map of the campaign nor a level of the game");
                continue;
            }
            out.push_back(l);
        }
    }
    for (const std::string& m : c.maps)
        if (!reached.count(Lower(m))) out.push_back("  (" + m + " is never reached by an exit)");
    if (problems) *problems = bad;
    return out;
}

bool BuildCampaign(const Archive& a, const Campaign& c, std::string& boot, std::string& log) {
    int bad = 0;
    const std::vector<std::string> check = CheckCampaign(c, &bad);
    if (bad) {
        log = "Not built: ";
        for (const std::string& l : check)
            if (!l.empty() && l[0] == '!') log += l.substr(2) + "; ";
        return false;
    }
    std::string msg;
    StopCampaign(a.GameDir(), msg);  // the last one played goes
    const std::string pack = PackDir(a.GameDir());
    std::string list = "title=" + c.title + "\nstart=camp01\n";
    log = c.title + ":\n";
    const int n = std::min(static_cast<int>(c.maps.size()), kMax);
    for (int i = 0; i < n; ++i) {
        mapcore::Map m;
        std::string err;
        if (!mapcore::Load(c.dir + c.maps[static_cast<size_t>(i)] + ".map", m, err)) {
            log += c.maps[static_cast<size_t>(i)] + ": " + err;
            return false;
        }
        LevelDoc d;
        std::string l;
        if (!CompileOnGym(a, m, Slot(i), d, l)) {
            log += c.maps[static_cast<size_t>(i)] + ": " + l;
            return false;
        }
        if (!SaveBuilt(d, pack, err)) {
            log += err;
            return false;
        }
        // its exits, with the campaign's map names turned into its levels' (camp01..)
        std::vector<mapcore::Exit> ex;
        std::vector<mapcore::Spawn> sp;
        mapcore::ExitsOf(m, mapcore::Options(), ex, sp);
        for (mapcore::Exit& x : ex) {
            const int t = IndexOf(c, x.map);
            if (t >= 0 && t < kMax) x.map = Slot(t);
        }
        WriteExits(pack, Crc32Upper(Slot(i).c_str()), ex.empty() && sp.empty() ? std::string() : mapcore::ExitsText(ex, sp));
        list += Slot(i) + " " + c.maps[static_cast<size_t>(i)] + "\n";
        log += "  " + Slot(i) + " " + c.maps[static_cast<size_t>(i)] + ": " + l + " " + std::to_string(ex.size()) + " exit(s).\n";
    }
    WriteFileAll(pack + "campaign.txt", Bytes(list.begin(), list.end()));
    boot = "camp01";
    return true;
}

std::string PlayingCampaign(const std::string& game) {
    Bytes b;
    if (!ReadFileAll(PackDir(game) + "campaign.txt", b)) return "";
    const std::string t(b.begin(), b.end());
    const size_t i = t.find("title="), e = t.find('\n');
    return i == 0 ? t.substr(6, e == std::string::npos ? std::string::npos : e - 6) : "";
}

bool StopCampaign(const std::string& game, std::string& msg) {
    const std::string pack = PackDir(game);
    for (const char* sub : {"res\\Levels\\", "res\\Datasets\\", "exits\\"}) {
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA((pack + sub + "*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileA((pack + sub + fd.cFileName).c_str());
            while (FindNextFileA(f, &fd));
            FindClose(f);
        }
        RemoveDirectoryA((pack + sub).c_str());
    }
    RemoveDirectoryA((pack + "res").c_str());
    DeleteFileA((pack + "campaign.txt").c_str());
    RemoveDirectoryA(pack.c_str());
    msg = "No campaign is set up to play: the game is as before.";
    return true;
}

bool NewCampaign(const std::string& game, const std::string& name, std::string& msg) {
    std::string n = name;
    for (char& ch : n)
        if (std::strchr("\\/:*?\"<>|", ch)) ch = '_';
    if (n.empty()) n = "My campaign";
    const std::string dir = game + "mods\\campaigns\\" + n + "\\";
    if (GetFileAttributesA(dir.c_str()) != INVALID_FILE_ATTRIBUTES) {
        msg = "There is a campaign named " + n + " already.";
        return false;
    }
    MakeDirs(dir);
    const std::string ini = "[Campaign]\r\nTitle=" + n + "\r\nDescription=Two rooms, each with a gate to the other\r\nStart=first\r\nMaps=first,second\r\n";
    const std::string a = Room("gym_grass", "c00_ws_rockwall", "second", "from_first", "from_second");
    const std::string b = Room("iceland_jm_cave_floor", "iceland_jm_cave_wall", "first", "from_second", "from_first");
    bool ok = WriteFileAll(dir + "campaign.ini", Bytes(ini.begin(), ini.end())) && WriteFileAll(dir + "first.map", Bytes(a.begin(), a.end())) &&
              WriteFileAll(dir + "second.map", Bytes(b.begin(), b.end()));
    msg = ok ? "Made " + dir + ": two rooms (first.map, second.map) linked by gates. Open them in the Map Editor to change them." : "Could not write " + dir;
    return ok;
}

}  // namespace studio
