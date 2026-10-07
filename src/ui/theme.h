// Look of the ptlefix UI (F1 menu and launcher): "Journal" mimics the game's expedition notebook
// (parchment pages, ink, hand-lettered type); "Dark" is the plain ImGui look.
#pragma once

struct ImFont;

namespace theme {

enum Style { Journal = 0, Dark = 1 };

void LoadFonts();                       // once, before the backends build the atlas
void Apply(int style, float scale);     // colours, sizes and default font; safe to call any time
void Decorate();                        // page edges / frame for the current window (call after Begin)
ImFont* Heading();
ImFont* Plain();                        // the plain UI font (Segoe UI or ImGui's default)                      // small-caps hand font (journal), or the default font

}  // namespace theme
