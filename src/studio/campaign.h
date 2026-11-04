// Campaigns: a set of the player's own maps linked by level exits, played one after the other.
//
// A campaign is a folder, Game\mods\campaigns\<name>\, with its maps (.map files, made in the Map
// Editor) and campaign.ini:
//     [Campaign]
//     Title=The Lost Temple
//     Description=Three rooms and a pond
//     Start=entrance          (the map it starts in; default: the first)
//     Maps=entrance,cave,temple   (the order; default: Start, then the others by name)
// In the maps, a trigger_changelevel brush (Map Editor: Tools > Make level exit) goes to the map its
// "map" key names (another map of the campaign by file name, a slot u01.., or a game level a04), at
// the info_teleport_destination its "spawn" key names there.
//
// Playing one builds every map into levels camp01..camp16 (on the gym's level and dataset, like the Map
// Editor's new maps) in the mod pack "Campaign" (Game\mods\packs\Campaign: the only one played at a
// time, so the player's own slots u01..u08 are never touched), with the exits turned into level names
// (exits\<hash>.txt, which ptlefix follows: src/qol/exits.cpp), and starts the game in the first.
#pragma once
#include <string>
#include <vector>

namespace studio {

class Archive;

struct Campaign {
    std::string dir;    // ...\mods\campaigns\<name>\ (trailing backslash)
    std::string name;   // the folder's name
    std::string title, description, start;
    std::vector<std::string> maps;  // file stems, in order (the start first)
};

std::vector<Campaign> Campaigns(const std::string& gameDir);
// what a check finds: one line per map, its exits and where they go; problems start with "!"
std::vector<std::string> CheckCampaign(const Campaign& c, int* problems = nullptr);
// builds the campaign into the Campaign pack; `bootLevel` gets its first level ("camp01")
bool BuildCampaign(const Archive& a, const Campaign& c, std::string& bootLevel, std::string& log);
// the Campaign pack: what is in it (its title, "" if none), and taking it out
std::string PlayingCampaign(const std::string& gameDir);
bool StopCampaign(const std::string& gameDir, std::string& msg);
// a new campaign: two small rooms linked both ways, to start from
bool NewCampaign(const std::string& gameDir, const std::string& name, std::string& msg);

}  // namespace studio
