// campaign_tool.exe <Game\> new|check|build|stop [name]: the launcher's Campaigns tab without the launcher
#include <cstdio>
#include <string>

#include "../../../src/core/config.h"
#include "../../../src/studio/archive.h"
#include "../../../src/studio/campaign.h"

FixConfig g_cfg;
static std::string g_cfgPath;
const char* ConfigPath() { return g_cfgPath.c_str(); }

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    const std::string game = argv[1], cmd = argv[2], name = argc > 3 ? argv[3] : "";
    g_cfgPath = game + "ptlefix.ini";
    std::string msg;
    if (cmd == "new") return std::printf("%s\n", (studio::NewCampaign(game, name, msg), msg).c_str()), 0;
    if (cmd == "stop") return std::printf("%s\n", (studio::StopCampaign(game, msg), msg).c_str()), 0;
    for (const studio::Campaign& c : studio::Campaigns(game)) {
        if (c.name != name) continue;
        int bad = 0;
        for (const std::string& l : studio::CheckCampaign(c, &bad)) std::printf("%s\n", l.c_str());
        if (cmd != "build") return bad ? 2 : 0;
        studio::Archive a;
        if (!a.Open(game)) return std::printf("no archives\n"), 1;
        std::string boot, log;
        const bool ok = studio::BuildCampaign(a, c, boot, log);
        std::printf("%s\nboot %s\n", log.c_str(), boot.c_str());
        return ok ? 0 : 3;
    }
    std::printf("no campaign %s\n", name.c_str());
    return 1;
}
