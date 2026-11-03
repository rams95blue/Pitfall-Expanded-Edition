// PTLE Map Editor: the open map and everything done to it. Portable (no Windows, no ImGui):
// tests/editor_tests.cpp drives it natively.
//
// The selection and the hidden state live in the map itself (Brush::ed, Entity::ed, Face::ed), so
// they follow brushes through every operation that renumbers them. Every change goes through
// Begin(label), which keeps a snapshot for undo (the map's text plus those flags).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../mapcore/geom.h"
#include "../mapcore/mapfile.h"

namespace editor {

using mapcore::Brush;
using mapcore::Entity;
using mapcore::Face;
using mapcore::Map;
using mapcore::Vec3;

enum : uint8_t { kSel = 1, kHidden = 2 };

class Doc {
public:
    Map map;
    std::string path;   // the file ("" = not saved yet)
    bool dirty = false;
    int changes = 0;    // counts every change, the selection's too (views use it to know when to rebuild)
    int edits = 0;      // counts changes to the map itself (undo steps, opening)
    bool groupSelect = true;  // picking a brush of a func_group / func_detail picks the whole group
    bool texLock = true;

    // ---- undo
    void Begin(const std::string& label);  // before a change: snapshot, dirty
    bool Undo();
    bool Redo();
    std::string UndoLabel() const { return undo_.empty() ? "" : undo_.back().label; }
    std::string RedoLabel() const { return redo_.empty() ? "" : redo_.back().label; }
    const std::vector<std::string> History() const;  // oldest first
    void ClearHistory() { undo_.clear(), redo_.clear(); }
    void Touch() { ++changes; }

    // ---- selection
    void ClearSelection();
    void SelectBrush(int ent, int brush, bool toggle);  // honours groupSelect
    void SelectEntity(int ent, bool toggle);
    void SelectAll();
    void InvertSelection();
    int SelectedBrushes() const;
    int SelectedPoints() const;  // point entities
    int SelectedFaces() const;
    bool HasSelection() const { return SelectedBrushes() || SelectedPoints(); }
    bool SelectionBounds(Vec3& lo, Vec3& hi) const;
    void ForSelectedBrushes(const std::function<void(int ent, int brush, Brush&)>& fn);
    void ClearFaceSelection();
    void SelectFace(int ent, int brush, int face, bool toggle);
    bool Visible(int ent, int brush) const;  // not hidden (nor its entity)

    // ---- changes (each one undoable)
    bool TransformSelection(const mapcore::Xform& x, const std::string& label);  // false: a brush would degenerate (nothing done)
    // a live drag: map = base with the selection transformed, no undo step (the drag Begin()s once)
    bool PreviewTransform(const Map& base, const mapcore::Xform& x);
    void Nudge(Vec3 d);
    void DeleteSelection();
    void DuplicateSelection(Vec3 offset);
    std::string CopySelection() const;  // .map text (TrenchBroom / J.A.C.K. / Hammer export paste it too)
    bool Paste(const std::string& text, Vec3 offset, std::string& msg);
    int Carve();                  // the selected brushes cut out of every other brush they touch
    int HollowSelection(double wall);
    int ClipSelection(Vec3 n, double d, int keep);  // keep: 0 both, 1 front, 2 back
    void GroupSelection(const std::string& cls);   // into a new func_group / func_detail
    void UngroupSelection();                         // back into the world
    void HideSelection();
    void HideUnselected();
    void UnhideAll();
    void SetMaterial(const std::string& tex);  // the selected faces, or every face of the selected brushes
    void AddBrush(const Brush& b, const std::string& label);  // into the world, selected alone
    void AddBrushes(const std::vector<Brush>& bs, const std::string& label);
    int SelectByMaterial(const std::string& tex, bool add);  // brushes with any face of it
    int SelectByClass(const std::string& cls, bool add);
    void AddEntity(const Entity& e, const std::string& label);
    void ReplaceMap(Map m, const std::string& label);  // (a check's fix, a new map)
    int FixAll(const std::vector<mapcore::Problem>& problems);

    // ---- files
    bool Open(const std::string& path, std::string& msg, std::vector<std::string>* warnings);
    bool SaveTo(const std::string& path, std::string& msg);
    void New(Map m);

private:
    struct Snap {
        std::string label, text;
        std::vector<uint8_t> flags;
    };
    std::vector<Snap> undo_, redo_;
    size_t undoBytes_ = 0;
    Snap Take(const std::string& label) const;
    void Apply(const Snap& s);
    int GroupOf(int ent) const;  // ent itself if it is a brush entity other than the world, else -1
};

// a new map: a floor, four walls, a light and the start point
Map EmptyRoom();
// the same room with a pond of water (func_water) in a pit
Map PondRoom();

}  // namespace editor
