// Launcher > Levels: the level studio. Every level of the game (story, unused, the Xbox prototype's)
// opened in a 3D view with its objects: moved, copied, removed, brought in from any other level
// (with what they need), the level's scripts disassembled and edited, and its problems checked and
// fixed. Saved as a copy (a mod pack), never over the game's files.
#pragma once
#include <d3d9.h>

#include <functional>
#include <string>

namespace studio {

void SetGameDir(const std::string& dir);
void SetDevice(IDirect3DDevice9* dev);
void OnDeviceLost();  // before IDirect3DDevice9::Reset
// how the launcher starts the game (after the studio wrote [Debug] BootMap / RepairMap)
void SetPlay(std::function<void()> play);
void Tab();
// Launcher > Maps > Campaigns: the player's campaigns (campaign.h): checked, played, made
void CampaignTab();

}  // namespace studio
