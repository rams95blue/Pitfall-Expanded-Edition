// PTLE Map Editor.exe: what the window's parts share. A Hammer-style editor for the game's brush
// maps (Valve 220 .map, the files the game builds its new maps from): a 3D view and three 2D views
// (top, front, side), tools (select, block, entity, clip, faces), and panels (properties,
// materials, entities, problems, history). doc.h holds the map; this is the editor around it.
#pragma once
#include <d3d9.h>

#include <string>
#include <vector>

#include "doc.h"
#include "imgui.h"

namespace editor {

enum Tool { ToolSelect = 0, ToolBlock, ToolEntity, ToolClip, ToolFaces, ToolVertex, ToolCount };
enum Prim { PrimBox = 0, PrimRamp, PrimCylinder, PrimPyramid, PrimStairs, PrimArch, PrimCount };

struct Settings {
    int gridIdx = 4;            // kGrids
    bool snap = true;
    int autosaveMin = 3;        // 0 = off
    int cylinderSides = 12;
    int prim = PrimBox;
    int rampDir = 0;            // 0 +x, 1 -x, 2 +y, 3 -y (ramps and stairs)
    int stairStep = 16;         // the height of a step (stairs)
    int archSegments = 8;
    double archThick = 32;
    std::string material = "gym_grass", topMaterial = "kg_walkway";
    std::string entityClass = "light";
    double hollowWall = 16;
    int clipKeep = 0;           // 0 both, 1 front, 2 back
    bool wire3d = false;        // the 3D view in wireframe
    bool tex3d = true;          // the 3D view with the game's textures (and the levels' baked light)
    float sidebar = 360;
    std::vector<std::string> recent;
};

struct App {
    Doc doc;
    Settings set;
    Tool tool = ToolSelect;
    std::string gameDir;   // the Game folder (trailing backslash), "" if not found
    std::string selfDir;   // the editor's folder
    std::string status;    // the status bar's message
    double statusAt = 0;
    int maximized = -1;    // a view shown alone (0 3D, 1 top, 2 front, 3 side), -1 the four
    int lastView = 1;      // the 2D view last used (rotate / flip act in its plane)
    std::vector<std::string> openWarnings;  // what the last open left out
    std::vector<mapcore::Problem> problems;
    bool problemsStale = true;
    int checkedEdits = -1;  // the doc's edits when the problems were found
    std::string buildLog;
    // depth range for the block / entity tools in each 2D view (from the last block)
    double depthLo[3] = {0, -64, -64}, depthHi[3] = {64, 64, 64};
};
extern App g_app;

extern const double kGrids[];
extern const int kGridCount;
double Grid();
double Snap(double v);
void Say(const std::string& s);  // the status bar (and the log)
void Log(const char* fmt, ...);

// colours of materials (the game's textures are not loaded: a colour per kind of surface)
ImU32 MaterialColor(const std::string& tex, float shade = 1.0f, int alpha = 255);

// views
void Views3DSetDevice(IDirect3DDevice9* dev);
void Views3DDeviceLost();
void Draw3DView(ImVec2 size, bool focused);
void Draw2DView(int which, ImVec2 size);  // which: 0 top, 1 front, 2 side
void CenterViewsOn(mapcore::Vec3 lo, mapcore::Vec3 hi);
void FrameAll();
void FrameBackdrop();
void SetCam(double x, double y, double z, double yaw, double pitch);
mapcore::Vec3 PlaceAhead();  // in front of the 3D camera, on the grid (views.cpp)
void GameObjectsWindow();    // Tools > Game objects (objects.cpp)
extern bool g_objectsOpen;
void GameObjectsOpen(const std::string& key, const std::string& filter);
std::vector<mapcore::Brush> MakePrimsAt(mapcore::Vec3 lo, mapcore::Vec3 hi);  // the Block tool's current shape  // the views on the game level under the map

// panels
void DrawSidebar();
void RunCheck();

// commands shared by menus, keys and context menus
void CmdCopy(bool cut);
void CmdPaste(bool inPlace);
void CmdRotate(double degrees);
void CmdFlip(bool vertical);
void CmdCarve();
void CmdHollow();
void CmdSnapToGrid();
void CmdCenterOnSelection();
void CmdDelete();
void CmdDuplicate();
void CmdTransform();  // the Transform dialog (Ctrl+M)
extern const char* const kPrimNames[];

}  // namespace editor
