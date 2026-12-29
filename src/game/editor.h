// editor.h - in-game editor mode (F1): fly camera + place/delete
// props, buildings, vehicles and loot, saved to a layout file the
// match reloads on spawn. Z-up, metres.
//
// This module is the portable core: the placed-object list, the
// fly camera, selection state and the layout file format. The map
// session (app/map_app) owns applying objects to the live match -
// collision brushes for props/buildings, real Vehicle/LootPickup
// entries for vehicles/loot - and the GPU scene draws them (plus
// the placement ghost). Keeping the list here means layout
// save/load and placement rules are headless-testable.
//
// Controls (wired in lobby_app, shown on the editor HUD):
//   F1        toggle editor (in the lobby: enter map + editor)
//   WASD/mouse fly, Space up, Ctrl down, Shift fast
//   Tab       cycle kind (prop/building/vehicle/loot)
//   Q / E     cycle variant within the kind
//   LMB       place at the aim point (ground + grid snapped)
//   Shift+LMB brush: keep placing while held, spaced apart
//   RMB / Del delete nearest placed object to the aim point
//   F         pick (eyedropper): copy nearest object's kind/
//             variant/yaw/scale into the ghost + select it
//   G         duplicate selected/nearest at the aim point
//   Ctrl+Z / Ctrl+Y  undo / redo (place/delete/duplicate/
//             transform/clear, 64 steps)
//   B         cycle grid snap 0.5/1/2/5/off
//   N         cycle angle snap 15/45/90/1 deg
//   R         rotate ghost by angle snap (Shift+R back), Z/X scale
//   Shift+Del clear all placed objects (undoable)
//   F5 save layout, F9 load layout, F2 weather, F3 +1 hour
//   ESC       leave editor (back to the player body)
//
// Layout file (config game.editorLayout, default editor_layout.txt;
// human-editable text, one object per line):
//   # NewEngine editor layout v2
//   map terrain_snow_1917
//   biome snow
//   seed 1917
//   timeOfDay 18.5
//   weather rain
//   object prop crate 12.0 -4.5 0.0 45 1
//   object building house 30 8 0 90 1
//   object vehicle buggy 5 5 0 0 1
//   object loot health 6 5 0 0 1
// Columns: kind variant x y z yawDeg scale. z is the base (ground
// the object stands on). Unknown lines are skipped with a count;
// a file with no valid objects still loads (empty layout).
#pragma once

#include <core/math.h>
#include "environment.h" // WeatherKind for the layout snapshot

#include <cstdint>
#include <string>
#include <vector>

namespace ne::game {

enum class EditorObjectKind : uint8_t {
    Prop, Building, Vehicle, Loot, Count
};

// Variant tables (index = EditorObject::variant; appended
// variants keep old layout files valid).
//   prop:     crate, barrel, sandbags, tree, rock, wall,
//             pine, cactus, deadtree
//   building: cottage, house, warehouse, bunker (hollow, door)
//   vehicle:  buggy
//   loot:     ammo, health, armor, weapon
int EditorVariantCount(EditorObjectKind kind);
const char* EditorKindName(EditorObjectKind kind);    // "prop" ...
const char* EditorVariantName(EditorObjectKind kind, int variant);
bool EditorParseKind(const std::string& text, EditorObjectKind& out);
bool EditorParseVariant(EditorObjectKind kind, const std::string& text,
                        int& outVariant);

// Footprint (half extents x/y) + height of an object at scale 1:
// collision brush, ghost box and delete radius all derive from it.
struct EditorObjectDims {
    float halfX = 0.5f, halfY = 0.5f, height = 1.0f;
};
EditorObjectDims EditorDims(EditorObjectKind kind, int variant);

struct EditorObject {
    uint32_t id = 0; // stable within a layout (session tags entities)
    EditorObjectKind kind = EditorObjectKind::Prop;
    int variant = 0;
    Vec3 position; // base centre (stands on position.z)
    float yawDeg = 0.0f;
    float scale = 1.0f;
};

struct EditorLayout {
    std::vector<EditorObject> objects;
    uint32_t nextId = 1;
    std::string mapName;          // informational (saved map)
    std::string biome;            // terrain biome, "" = authored
    uint32_t terrainSeed = 0;     // island seed the layout was
                                  // placed on (0 = unknown/map)
    bool hasEnvironment = false;  // timeOfDay/weather lines present
    float timeOfDay = 10.5f;
    WeatherKind weather = WeatherKind::Clear;

    int CountByKind(EditorObjectKind kind) const;
    // "12 OBJECTS - 8 PROP 2 BUILDING 1 VEHICLE 1 LOOT"
    std::string SummaryLine() const;

    EditorObject* Find(uint32_t id);
    const EditorObject* Find(uint32_t id) const;
    bool Remove(uint32_t id);
    // Nearest object whose footprint centre is within maxDist of
    // point (delete aiming); nullptr when nothing is close.
    const EditorObject* Nearest(Vec3 point, float maxDist) const;
};

// Text form (see header). Parse is forgiving: bad lines are
// counted in skippedLines and ignored, never fatal.
std::string SerializeEditorLayout(const EditorLayout& layout);
bool ParseEditorLayout(const std::string& text, EditorLayout& out,
                       int& skippedLines);
bool SaveEditorLayoutFile(const std::string& path,
                          const EditorLayout& layout,
                          std::string& error);
bool LoadEditorLayoutFile(const std::string& path, EditorLayout& out,
                          std::string& error);

// Per-frame editor input, abstracted by the caller like MapInput.
struct EditorInput {
    float moveForward = 0.0f, moveRight = 0.0f, moveUp = 0.0f;
    float lookDX = 0.0f, lookDY = 0.0f; // raw mouse counts
    bool fast = false;                  // Shift: 4x fly speed
};

class Editor {
public:
    bool active = false;
    Vec3 cameraPos;             // fly camera eye (world, Z-up)
    float yawDeg = 0.0f;        // CCW from +X, like the player
    float pitchDeg = -18.0f;
    float flySpeed = 14.0f;     // m/s (Shift multiplies)
    EditorObjectKind selectedKind = EditorObjectKind::Prop;
    int selectedVariant = 0;
    float ghostYawDeg = 0.0f;   // placement rotation (R)
    float ghostScale = 1.0f;    // placement scale (Z/X)
    float snapStep = 0.5f;      // grid snap metres (0 = off, B)
    float angleSnapDeg = 15.0f; // rotate step degrees (N)
    float brushSpacing = 4.0f;  // min metres between brush stamps
    uint32_t selectedId = 0;    // last placed/picked object
    EditorLayout layout;
    std::string status;         // last action, for the HUD

    // Enter at the player's eye/heading; leave back to the body
    // (the player never moved - only the camera flew).
    void Enter(Vec3 eye, float yaw, float pitch);
    void Exit() { active = false; }
    void Tick(const EditorInput& input, float dt,
              float mouseSensitivityDeg);
    Vec3 Forward() const;
    // "PROP CRATE" style label for the HUD.
    std::string SelectedLabel() const;
    void CycleKind(int dir);
    void CycleVariant(int dir);
    void RotateGhost(float deg);
    void ScaleGhost(float factor);
    // Grid-snap a point the way Place will (z untouched).
    Vec3 SnapPoint(Vec3 point) const;
    void CycleSnapStep();   // 0.5 -> 1 -> 2 -> 5 -> off -> 0.5
    void CycleAngleSnap();  // 15 -> 45 -> 90 -> 1 -> 15
    std::string SnapLabel() const; // "SNAP 0.5M ANGLE 15"
    // Add the selected object at a ground point (session raycasts
    // the aim point and snaps z). Returns the new object.
    const EditorObject& Place(Vec3 groundPoint);
    // Brush stamp (Shift+LMB held): places only when the aim
    // point has moved brushSpacing from the last stamp (or the
    // footprint width, whichever is larger). True = placed;
    // the new object is layout.objects.back().
    bool TryBrushPlace(Vec3 groundPoint);
    void EndBrush() { brushActive_ = false; }
    // Delete the object nearest the aim point. Returns its id
    // (0 = nothing deleted) so the session can drop its entities.
    uint32_t DeleteNearest(Vec3 aimPoint, float maxDist = 6.0f);
    // Pick/eyedropper (F): select the nearest object and copy
    // its kind/variant/yaw/scale into the ghost. 0 = none near.
    uint32_t PickNearest(Vec3 aimPoint, float maxDist = 8.0f);
    const EditorObject* Selected() const {
        return layout.Find(selectedId);
    }
    // Duplicate the selected (else nearest) object at a ground
    // point with a fresh id. Returns the copy, or nullptr.
    const EditorObject* DuplicateAt(Vec3 groundPoint,
                                    Vec3 aimPoint);
    // Transform the selected object in place (undoable). The
    // session re-applies its entities afterwards.
    bool MoveSelectedTo(Vec3 groundPoint);
    bool RotateSelected(float deg);
    bool ScaleSelected(float factor);
    bool DeleteSelected();
    // Remove every placed object (undoable). Returns count.
    int ClearAll();
    // Undo/redo over layout snapshots (place/delete/duplicate/
    // transform/clear). Session refreshes live entities after.
    bool Undo();
    bool Redo();
    bool CanUndo() const { return !undoStack_.empty(); }
    bool CanRedo() const { return !redoStack_.empty(); }
    int UndoDepth() const { return int(undoStack_.size()); }
    // Layout replaced from disk: history/selection reset.
    void ResetHistory();

private:
    struct Snapshot {
        std::vector<EditorObject> objects;
        uint32_t nextId = 1;
        uint32_t selectedId = 0;
    };
    Snapshot TakeSnapshot() const;
    void RestoreSnapshot(const Snapshot& snapshot);
    void PushHistory(); // call BEFORE mutating the layout
    std::vector<Snapshot> undoStack_;
    std::vector<Snapshot> redoStack_;
    bool brushActive_ = false;
    Vec3 lastBrushPoint_{};
};

} // namespace ne::game
