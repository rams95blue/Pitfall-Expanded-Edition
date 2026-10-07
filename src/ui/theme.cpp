#include "theme.h"

#include <windows.h>

#include <cstddef>
#include <cstring>

#include "../../third_party/imgui/imgui.h"

namespace theme {

extern const unsigned char kPatrickHand[];
extern const size_t kPatrickHandSize;
extern const unsigned char kPatrickHandSC[];
extern const size_t kPatrickHandSCSize;

namespace {

ImFont* g_hand = nullptr;
ImFont* g_handSC = nullptr;
ImFont* g_plain = nullptr;
int g_style = Journal;

ImVec4 Hex(unsigned rgb, float a = 1.0f) {
    return ImVec4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, a);
}

void JournalColors(ImGuiStyle& st) {
    ImVec4* c = st.Colors;
    const ImVec4 page = Hex(0xC9BA91), pageDark = Hex(0xB4A379), pageDarker = Hex(0xA49166), ink = Hex(0x2B1F12),
                 inkSoft = Hex(0x6E5E43), rust = Hex(0x8E2F1C), rustHi = Hex(0xA8402A), edge = Hex(0x5A4630);
    c[ImGuiCol_Text] = ink;
    c[ImGuiCol_TextDisabled] = inkSoft;
    c[ImGuiCol_WindowBg] = page;
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = Hex(0xD3C59F);
    c[ImGuiCol_Border] = edge;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = pageDark;
    c[ImGuiCol_FrameBgHovered] = pageDarker;
    c[ImGuiCol_FrameBgActive] = Hex(0x978559);
    c[ImGuiCol_TitleBg] = Hex(0xA8966B);
    c[ImGuiCol_TitleBgActive] = Hex(0xB29F73);
    c[ImGuiCol_TitleBgCollapsed] = Hex(0xA8966B);
    c[ImGuiCol_MenuBarBg] = pageDark;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0.04f);
    c[ImGuiCol_ScrollbarGrab] = Hex(0x8F7B55);
    c[ImGuiCol_ScrollbarGrabHovered] = Hex(0x7A6646);
    c[ImGuiCol_ScrollbarGrabActive] = Hex(0x665338);
    c[ImGuiCol_CheckMark] = rust;
    c[ImGuiCol_SliderGrab] = Hex(0x5E4129);
    c[ImGuiCol_SliderGrabActive] = rust;
    c[ImGuiCol_Button] = Hex(0xAD9A6C);
    c[ImGuiCol_ButtonHovered] = Hex(0x9E8A5B);
    c[ImGuiCol_ButtonActive] = Hex(0x8C784B);
    c[ImGuiCol_Header] = Hex(0xB6A57B);
    c[ImGuiCol_HeaderHovered] = pageDarker;
    c[ImGuiCol_HeaderActive] = Hex(0x978559);
    c[ImGuiCol_Separator] = Hex(0x7A6647);
    c[ImGuiCol_SeparatorHovered] = rust;
    c[ImGuiCol_SeparatorActive] = rustHi;
    c[ImGuiCol_ResizeGrip] = Hex(0x7A6647, 0.5f);
    c[ImGuiCol_ResizeGripHovered] = rust;
    c[ImGuiCol_ResizeGripActive] = rustHi;
    c[ImGuiCol_Tab] = Hex(0xAE9C70);
    c[ImGuiCol_TabHovered] = Hex(0xC1B086);
    c[ImGuiCol_TabSelected] = page;
    c[ImGuiCol_TabSelectedOverline] = rust;
    c[ImGuiCol_TabDimmed] = Hex(0xAE9C70);
    c[ImGuiCol_TabDimmedSelected] = page;
    c[ImGuiCol_TabDimmedSelectedOverline] = Hex(0x7A6647);
    c[ImGuiCol_PlotLines] = ink;
    c[ImGuiCol_PlotHistogram] = rust;
    c[ImGuiCol_TableHeaderBg] = pageDark;
    c[ImGuiCol_TableBorderStrong] = Hex(0x7A6647);
    c[ImGuiCol_TableBorderLight] = Hex(0x9C8A62);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(0.3f, 0.2f, 0.1f, 0.06f);
    c[ImGuiCol_TextSelectedBg] = Hex(0x8E2F1C, 0.35f);
    c[ImGuiCol_DragDropTarget] = rust;
    c[ImGuiCol_NavCursor] = rust;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.1f, 0.07f, 0.03f, 0.45f);
    c[ImGuiCol_CheckboxSelectedBg] = pageDark;
}

}  // namespace

void LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false;
    cfg.OversampleH = 2;
    std::strncpy(cfg.Name, "Patrick Hand", sizeof(cfg.Name) - 1);
    g_hand = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(kPatrickHand), static_cast<int>(kPatrickHandSize), 19.0f, &cfg);
    std::strncpy(cfg.Name, "Patrick Hand SC", sizeof(cfg.Name) - 1);
    g_handSC = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(kPatrickHandSC), static_cast<int>(kPatrickHandSCSize), 21.0f, &cfg);
    char font[MAX_PATH];
    GetWindowsDirectoryA(font, MAX_PATH);
    std::strcat(font, "\\Fonts\\segoeui.ttf");
    if (GetFileAttributesA(font) != INVALID_FILE_ATTRIBUTES) g_plain = io.Fonts->AddFontFromFileTTF(font, 16.0f);
    if (!g_plain) g_plain = io.Fonts->AddFontDefault();
}

void Apply(int style, float scale) {
    g_style = style;
    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    if (style == Dark) {
        ImGui::StyleColorsDark(&st);
        st.WindowRounding = 6.0f;
        st.FrameRounding = 4.0f;
        st.Colors[ImGuiCol_WindowBg].w = 0.94f;
        if (g_plain) ImGui::GetIO().FontDefault = g_plain;
    } else {
        JournalColors(st);
        st.WindowRounding = 3.0f;
        st.ChildRounding = 2.0f;
        st.FrameRounding = 2.0f;
        st.PopupRounding = 2.0f;
        st.GrabRounding = 2.0f;
        st.TabRounding = 3.0f;
        st.ScrollbarRounding = 2.0f;
        st.WindowBorderSize = 2.0f;
        st.FrameBorderSize = 1.0f;
        st.PopupBorderSize = 1.5f;
        st.TabBorderSize = 1.0f;
        st.WindowPadding = ImVec2(16, 14);
        st.FramePadding = ImVec2(7, 3);
        st.ItemSpacing = ImVec2(9, 6);
        st.WindowTitleAlign = ImVec2(0.5f, 0.5f);
        st.SeparatorTextBorderSize = 2.0f;
        st.SeparatorTextPadding = ImVec2(16, 4);
        st.Colors[ImGuiCol_Border].w = 1.0f;
        if (g_hand) ImGui::GetIO().FontDefault = g_hand;
    }
    st.ScaleAllSizes(scale);
    st.FontScaleDpi = scale;
}

ImFont* Plain() { return g_plain; }

ImFont* Heading() { return g_style == Journal && g_handSC ? g_handSC : nullptr; }

void Decorate() {
    if (g_style != Journal) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
    const float k = ImGui::GetStyle().FontScaleDpi;
    // darker, worn page edges
    const float e = 28.0f * k;
    const ImU32 dark = IM_COL32(70, 48, 24, 70), clear = IM_COL32(70, 48, 24, 0);
    dl->AddRectFilledMultiColor(p, ImVec2(p.x + s.x, p.y + e), dark, dark, clear, clear);
    dl->AddRectFilledMultiColor(ImVec2(p.x, p.y + s.y - e), ImVec2(p.x + s.x, p.y + s.y), clear, clear, dark, dark);
    dl->AddRectFilledMultiColor(p, ImVec2(p.x + e, p.y + s.y), dark, clear, clear, dark);
    dl->AddRectFilledMultiColor(ImVec2(p.x + s.x - e, p.y), ImVec2(p.x + s.x, p.y + s.y), clear, dark, dark, clear);
    // inked double rule just inside the edge, like the notebook's page border
    const float i1 = 5.0f * k, i2 = 8.0f * k;
    dl->AddRect(ImVec2(p.x + i1, p.y + i1), ImVec2(p.x + s.x - i1, p.y + s.y - i1), IM_COL32(60, 44, 26, 150), 2.0f * k, 0, 1.5f * k);
    dl->AddRect(ImVec2(p.x + i2, p.y + i2), ImVec2(p.x + s.x - i2, p.y + s.y - i2), IM_COL32(60, 44, 26, 90), 2.0f * k, 0, 1.0f * k);
}

}  // namespace theme
