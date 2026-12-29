// editor.cpp - see editor.h.
#include "editor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace ne::game {
namespace {

const char* const kPropVariants[] = {"crate", "barrel", "sandbags",
                                     "tree",  "rock",   "wall",
                                     "pine",  "cactus", "deadtree"};
const char* const kBuildingVariants[] = {"cottage", "house",
                                         "warehouse", "bunker"};
const char* const kVehicleVariants[] = {"buggy"};
const char* const kLootVariants[] = {"ammo", "health", "armor",
                                     "weapon"};

const char* const* VariantTable(EditorObjectKind kind, int& count) {
    switch (kind) {
        case EditorObjectKind::Building:
            count = 4; return kBuildingVariants;
        case EditorObjectKind::Vehicle:
            count = 1; return kVehicleVariants;
        case EditorObjectKind::Loot:
            count = 4; return kLootVariants;
        case EditorObjectKind::Prop:
        default:
            count = 9; return kPropVariants;
    }
}

std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}
std::string Upper(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    return s;
}

bool ParseFloat(const std::string& text, float& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    const float v = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0' || !std::isfinite(v))
        return false;
    out = v;
    return true;
}

float WrapYaw(float yaw) {
    while (yaw > 180.0f) yaw -= 360.0f;
    while (yaw < -180.0f) yaw += 360.0f;
    return yaw;
}

} // namespace

int EditorVariantCount(EditorObjectKind kind) {
    int count = 0;
    VariantTable(kind, count);
    return count;
}

const char* EditorKindName(EditorObjectKind kind) {
    switch (kind) {
        case EditorObjectKind::Building: return "building";
        case EditorObjectKind::Vehicle: return "vehicle";
        case EditorObjectKind::Loot: return "loot";
        case EditorObjectKind::Prop:
        default: return "prop";
    }
}

const char* EditorVariantName(EditorObjectKind kind, int variant) {
    int count = 0;
    const char* const* table = VariantTable(kind, count);
    if (variant < 0 || variant >= count) variant = 0;
    return table[variant];
}

bool EditorParseKind(const std::string& text, EditorObjectKind& out) {
    const std::string s = Lower(text);
    for (int i = 0; i < int(EditorObjectKind::Count); ++i) {
        if (s == EditorKindName(EditorObjectKind(i))) {
            out = EditorObjectKind(i);
            return true;
        }
    }
    return false;
}

bool EditorParseVariant(EditorObjectKind kind, const std::string& text,
                        int& outVariant) {
    const std::string s = Lower(text);
    int count = 0;
    const char* const* table = VariantTable(kind, count);
    for (int i = 0; i < count; ++i) {
        if (s == table[i]) {
            outVariant = i;
            return true;
        }
    }
    return false;
}

EditorObjectDims EditorDims(EditorObjectKind kind, int variant) {
    switch (kind) {
        case EditorObjectKind::Building:
            switch (variant) {
                case 0: return {3.5f, 3.0f, 3.0f};  // cottage
                case 2: return {7.0f, 5.0f, 5.0f};  // warehouse
                case 3: return {3.2f, 2.6f, 2.3f};  // bunker (low)
                default: return {4.5f, 3.5f, 3.2f}; // house
            }
        case EditorObjectKind::Vehicle:
            return {1.8f, 0.95f, 1.55f}; // buggy footprint
        case EditorObjectKind::Loot:
            return {0.32f, 0.32f, 0.5f}; // crate
        case EditorObjectKind::Prop:
        default:
            switch (variant) {
                case 1: return {0.34f, 0.34f, 0.95f}; // barrel
                case 2: return {1.1f, 0.45f, 0.85f};  // sandbags
                case 3: return {0.30f, 0.30f, 4.6f};  // tree (trunk)
                case 4: return {0.95f, 0.80f, 1.15f}; // rock
                case 5: return {2.2f, 0.22f, 2.1f};   // wall
                case 6: return {0.26f, 0.26f, 7.6f}; // pine (trunk)
                case 7: return {0.42f, 0.42f, 3.4f}; // cactus
                case 8: return {0.24f, 0.24f, 5.0f}; // deadtree
                default: return {0.55f, 0.55f, 1.1f}; // crate stack
            }
    }
}

EditorObject* EditorLayout::Find(uint32_t id) {
    for (EditorObject& o : objects)
        if (o.id == id) return &o;
    return nullptr;
}
const EditorObject* EditorLayout::Find(uint32_t id) const {
    for (const EditorObject& o : objects)
        if (o.id == id) return &o;
    return nullptr;
}
bool EditorLayout::Remove(uint32_t id) {
    const size_t before = objects.size();
    objects.erase(std::remove_if(objects.begin(), objects.end(),
                                 [&](const EditorObject& o) {
                                     return o.id == id;
                                 }),
                  objects.end());
    return objects.size() != before;
}
const EditorObject* EditorLayout::Nearest(Vec3 point,
                                          float maxDist) const {
    const EditorObject* best = nullptr;
    float bestScore = maxDist;
    for (const EditorObject& o : objects) {
        // Distance to the footprint edge, not the centre, so a
        // warehouse is deletable by aiming at its wall.
        const EditorObjectDims d = EditorDims(o.kind, o.variant);
        const float reach = std::max(d.halfX, d.halfY) * o.scale;
        Vec3 delta = o.position - point;
        delta.z = 0.0f;
        const float score = delta.Length() - reach;
        if (score < bestScore) {
            bestScore = score;
            best = &o;
        }
    }
    return best;
}

int EditorLayout::CountByKind(EditorObjectKind kind) const {
    int n = 0;
    for (const EditorObject& o : objects)
        if (o.kind == kind) ++n;
    return n;
}
std::string EditorLayout::SummaryLine() const {
    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "%zu OBJECTS - %d PROP %d BUILDING %d VEHICLE "
                  "%d LOOT",
                  objects.size(), CountByKind(EditorObjectKind::Prop),
                  CountByKind(EditorObjectKind::Building),
                  CountByKind(EditorObjectKind::Vehicle),
                  CountByKind(EditorObjectKind::Loot));
    return buf;
}

std::string SerializeEditorLayout(const EditorLayout& layout) {
    std::string out = "# NewEngine editor layout v2\n";
    char buf[256];
    if (!layout.mapName.empty())
        out += "map " + layout.mapName + "\n";
    if (!layout.biome.empty())
        out += "biome " + layout.biome + "\n";
    if (layout.terrainSeed) {
        std::snprintf(buf, sizeof(buf), "seed %u\n",
                      layout.terrainSeed);
        out += buf;
    }
    if (layout.hasEnvironment) {
        std::snprintf(buf, sizeof(buf), "timeOfDay %.3f\n",
                      double(layout.timeOfDay));
        out += buf;
        out += std::string("weather ") +
               WeatherName(layout.weather) + "\n";
    }
    for (const EditorObject& o : layout.objects) {
        std::snprintf(buf, sizeof(buf),
                      "object %s %s %.3f %.3f %.3f %.2f %.3f\n",
                      EditorKindName(o.kind),
                      EditorVariantName(o.kind, o.variant),
                      double(o.position.x), double(o.position.y),
                      double(o.position.z), double(o.yawDeg),
                      double(o.scale));
        out += buf;
    }
    return out;
}

bool ParseEditorLayout(const std::string& text, EditorLayout& out,
                       int& skippedLines) {
    out = EditorLayout{};
    skippedLines = 0;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        std::istringstream words(line);
        std::string head;
        if (!(words >> head)) continue;      // blank
        if (head[0] == '#' || head.rfind("//", 0) == 0) continue;
        head = Lower(head);
        if (head == "map") {
            std::string name;
            if (words >> name) out.mapName = name;
            else ++skippedLines;
        } else if (head == "biome") {
            std::string name;
            if (words >> name) out.biome = Lower(name);
            else ++skippedLines;
        } else if (head == "seed") {
            std::string value;
            if ((words >> value) &&
                value.find_first_not_of("0123456789") ==
                    std::string::npos)
                out.terrainSeed =
                    (uint32_t)std::strtoul(value.c_str(), nullptr, 10);
            else
                ++skippedLines;
        } else if (head == "timeofday") {
            std::string value;
            float hour = 0.0f;
            if ((words >> value) && ParseFloat(value, hour)) {
                out.timeOfDay = hour;
                out.hasEnvironment = true;
            } else {
                ++skippedLines;
            }
        } else if (head == "weather") {
            std::string value;
            if (words >> value) {
                out.weather = ParseWeather(value, out.weather);
                out.hasEnvironment = true;
            } else {
                ++skippedLines;
            }
        } else if (head == "object") {
            std::string kindText, variantText, xs, ys, zs, yaws,
                scales;
            EditorObjectKind kind;
            int variant = 0;
            float x = 0, y = 0, z = 0, yaw = 0, scale = 1.0f;
            const bool ok =
                (words >> kindText >> variantText >> xs >> ys >> zs >>
                 yaws) &&
                EditorParseKind(kindText, kind) &&
                EditorParseVariant(kind, variantText, variant) &&
                ParseFloat(xs, x) && ParseFloat(ys, y) &&
                ParseFloat(zs, z) && ParseFloat(yaws, yaw);
            if (!ok) {
                ++skippedLines;
                continue;
            }
            if ((words >> scales) && !ParseFloat(scales, scale))
                scale = 1.0f; // scale column optional
            EditorObject object;
            object.id = out.nextId++;
            object.kind = kind;
            object.variant = variant;
            object.position = {x, y, z};
            object.yawDeg = WrapYaw(yaw);
            object.scale = Clamp(scale, 0.25f, 4.0f);
            out.objects.push_back(object);
        } else {
            ++skippedLines;
        }
    }
    return true;
}

bool SaveEditorLayoutFile(const std::string& path,
                          const EditorLayout& layout,
                          std::string& error) {
    std::ofstream file(path, std::ios::trunc);
    if (!file) {
        error = "cannot write " + path;
        return false;
    }
    file << SerializeEditorLayout(layout);
    if (!file) {
        error = "write failed for " + path;
        return false;
    }
    return true;
}

bool LoadEditorLayoutFile(const std::string& path, EditorLayout& out,
                          std::string& error) {
    std::ifstream file(path);
    if (!file) {
        error = "cannot open " + path;
        return false;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    int skipped = 0;
    ParseEditorLayout(contents.str(), out, skipped);
    if (skipped > 0)
        error = std::to_string(skipped) + " bad lines skipped";
    return true;
}

// ---- fly camera + selection -------------------------------------------

void Editor::Enter(Vec3 eye, float yaw, float pitch) {
    active = true;
    cameraPos = eye;
    yawDeg = yaw;
    pitchDeg = Clamp(pitch, -89.0f, 89.0f);
    status = "EDITOR ON - TAB KIND Q/E VARIANT LMB PLACE";
}

Vec3 Editor::Forward() const {
    const float y = DegToRad(yawDeg), p = DegToRad(pitchDeg);
    return {std::cos(p) * std::cos(y), std::cos(p) * std::sin(y),
            std::sin(p)};
}

void Editor::Tick(const EditorInput& input, float dt,
                  float mouseSensitivityDeg) {
    if (!active || dt <= 0.0f) return;
    dt = std::min(dt, 0.1f);
    yawDeg = WrapYaw(yawDeg - input.lookDX * mouseSensitivityDeg);
    pitchDeg = Clamp(pitchDeg - input.lookDY * mouseSensitivityDeg,
                     -89.0f, 89.0f);
    const Vec3 fwd = Forward();
    const float y = DegToRad(yawDeg);
    const Vec3 right{std::sin(y), -std::cos(y), 0.0f};
    Vec3 wish = fwd * Clamp(input.moveForward, -1.0f, 1.0f) +
                right * Clamp(input.moveRight, -1.0f, 1.0f) +
                Vec3{0, 0, 1} * Clamp(input.moveUp, -1.0f, 1.0f);
    if (wish.Length() > 1.0f) wish = wish.Normalized();
    cameraPos = cameraPos +
                wish * (flySpeed * (input.fast ? 4.0f : 1.0f) * dt);
}

std::string Editor::SelectedLabel() const {
    return Upper(EditorKindName(selectedKind)) + " " +
           Upper(EditorVariantName(selectedKind, selectedVariant));
}

void Editor::CycleKind(int dir) {
    const int count = int(EditorObjectKind::Count);
    int next = (int(selectedKind) + dir) % count;
    if (next < 0) next += count;
    selectedKind = EditorObjectKind(next);
    selectedVariant =
        std::min(selectedVariant, EditorVariantCount(selectedKind) - 1);
    status = "SELECTED " + SelectedLabel();
}

void Editor::CycleVariant(int dir) {
    const int count = EditorVariantCount(selectedKind);
    int next = (selectedVariant + dir) % count;
    if (next < 0) next += count;
    selectedVariant = next;
    status = "SELECTED " + SelectedLabel();
}

void Editor::RotateGhost(float deg) {
    ghostYawDeg = WrapYaw(ghostYawDeg + deg);
    // Quantise to the angle snap so rows of walls/props line up
    // exactly (1 deg snap = effectively free rotation).
    if (angleSnapDeg > 0.01f)
        ghostYawDeg = WrapYaw(
            std::round(ghostYawDeg / angleSnapDeg) * angleSnapDeg);
    status = "ROTATE " + std::to_string(int(ghostYawDeg)) + " DEG";
}

void Editor::ScaleGhost(float factor) {
    ghostScale = Clamp(ghostScale * factor, 0.25f, 4.0f);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "SCALE %.2f", double(ghostScale));
    status = buf;
}

Vec3 Editor::SnapPoint(Vec3 point) const {
    if (snapStep <= 0.01f) return point;
    return {std::round(point.x / snapStep) * snapStep,
            std::round(point.y / snapStep) * snapStep, point.z};
}
void Editor::CycleSnapStep() {
    // 0.5 -> 1 -> 2 -> 5 -> off -> 0.5 ...
    if (snapStep < 0.75f) snapStep = 1.0f;
    else if (snapStep < 1.5f) snapStep = 2.0f;
    else if (snapStep < 3.5f) snapStep = 5.0f;
    else if (snapStep > 0.01f) snapStep = 0.0f;
    else snapStep = 0.5f;
    status = SnapLabel();
}
void Editor::CycleAngleSnap() {
    if (angleSnapDeg < 10.0f) angleSnapDeg = 15.0f;
    else if (angleSnapDeg < 30.0f) angleSnapDeg = 45.0f;
    else if (angleSnapDeg < 60.0f) angleSnapDeg = 90.0f;
    else angleSnapDeg = 1.0f;
    status = SnapLabel();
}
std::string Editor::SnapLabel() const {
    char buf[64];
    if (snapStep <= 0.01f)
        std::snprintf(buf, sizeof(buf), "SNAP OFF ANGLE %.0f",
                      double(angleSnapDeg));
    else
        std::snprintf(buf, sizeof(buf), "SNAP %.1fM ANGLE %.0f",
                      double(snapStep), double(angleSnapDeg));
    return buf;
}

// ---- history (layout snapshots) ------------------------------------------
Editor::Snapshot Editor::TakeSnapshot() const {
    Snapshot snapshot;
    snapshot.objects = layout.objects;
    snapshot.nextId = layout.nextId;
    snapshot.selectedId = selectedId;
    return snapshot;
}
void Editor::RestoreSnapshot(const Snapshot& snapshot) {
    layout.objects = snapshot.objects;
    layout.nextId = snapshot.nextId;
    selectedId = snapshot.selectedId;
    if (selectedId && !layout.Find(selectedId)) selectedId = 0;
    brushActive_ = false;
}
void Editor::PushHistory() {
    undoStack_.push_back(TakeSnapshot());
    if (undoStack_.size() > 64)
        undoStack_.erase(undoStack_.begin());
    redoStack_.clear(); // a new edit kills the redo branch
}
bool Editor::Undo() {
    if (undoStack_.empty()) {
        status = "NOTHING TO UNDO";
        return false;
    }
    redoStack_.push_back(TakeSnapshot());
    RestoreSnapshot(undoStack_.back());
    undoStack_.pop_back();
    status = "UNDO - " + layout.SummaryLine();
    return true;
}
bool Editor::Redo() {
    if (redoStack_.empty()) {
        status = "NOTHING TO REDO";
        return false;
    }
    undoStack_.push_back(TakeSnapshot());
    RestoreSnapshot(redoStack_.back());
    redoStack_.pop_back();
    status = "REDO - " + layout.SummaryLine();
    return true;
}
void Editor::ResetHistory() {
    undoStack_.clear();
    redoStack_.clear();
    selectedId = 0;
    brushActive_ = false;
}

const EditorObject& Editor::Place(Vec3 groundPoint) {
    PushHistory();
    EditorObject object;
    object.id = layout.nextId++;
    object.kind = selectedKind;
    object.variant = selectedVariant;
    // Grid snap keeps streets/rows tidy; z comes from the
    // session's ground snap (roof placement keeps roof height).
    object.position = SnapPoint(groundPoint);
    object.yawDeg = ghostYawDeg;
    object.scale = ghostScale;
    layout.objects.push_back(object);
    selectedId = object.id;
    status = "PLACED " + SelectedLabel() + " #" +
             std::to_string(object.id);
    return layout.objects.back();
}

bool Editor::TryBrushPlace(Vec3 groundPoint) {
    const EditorObjectDims dims =
        EditorDims(selectedKind, selectedVariant);
    const float footprint =
        std::max(dims.halfX, dims.halfY) * 2.0f * ghostScale;
    const float spacing = std::max(brushSpacing, footprint);
    if (brushActive_) {
        Vec3 delta = groundPoint - lastBrushPoint_;
        delta.z = 0.0f;
        if (delta.Length() < spacing) return false;
    }
    Place(groundPoint);
    brushActive_ = true;
    lastBrushPoint_ = layout.objects.back().position;
    status = "BRUSH " + SelectedLabel() + " #" +
             std::to_string(selectedId);
    return true;
}

uint32_t Editor::DeleteNearest(Vec3 aimPoint, float maxDist) {
    const EditorObject* nearest = layout.Nearest(aimPoint, maxDist);
    if (!nearest) {
        status = "NOTHING TO DELETE THERE";
        return 0;
    }
    const uint32_t id = nearest->id;
    status = "DELETED " +
             Upper(EditorKindName(nearest->kind)) + " #" +
             std::to_string(id);
    PushHistory();
    layout.Remove(id);
    if (selectedId == id) selectedId = 0;
    return id;
}

uint32_t Editor::PickNearest(Vec3 aimPoint, float maxDist) {
    const EditorObject* nearest = layout.Nearest(aimPoint, maxDist);
    if (!nearest) {
        status = "NOTHING TO PICK THERE";
        return 0;
    }
    selectedKind = nearest->kind;
    selectedVariant = nearest->variant;
    ghostYawDeg = nearest->yawDeg;
    ghostScale = nearest->scale;
    selectedId = nearest->id;
    status = "PICKED " + SelectedLabel() + " #" +
             std::to_string(selectedId);
    return selectedId;
}

const EditorObject* Editor::DuplicateAt(Vec3 groundPoint,
                                        Vec3 aimPoint) {
    const EditorObject* source = Selected();
    if (!source) source = layout.Nearest(aimPoint, 8.0f);
    if (!source) {
        status = "NOTHING TO DUPLICATE";
        return nullptr;
    }
    EditorObject copy = *source;
    PushHistory();
    copy.id = layout.nextId++;
    copy.position = SnapPoint(groundPoint);
    layout.objects.push_back(copy);
    selectedId = copy.id;
    selectedKind = copy.kind;
    selectedVariant = copy.variant;
    status = "DUPLICATED " + SelectedLabel() + " #" +
             std::to_string(copy.id);
    return &layout.objects.back();
}

bool Editor::MoveSelectedTo(Vec3 groundPoint) {
    EditorObject* object = layout.Find(selectedId);
    if (!object) {
        status = "NOTHING SELECTED - F TO PICK";
        return false;
    }
    PushHistory();
    object->position = SnapPoint(groundPoint);
    status = "MOVED #" + std::to_string(selectedId);
    return true;
}
bool Editor::RotateSelected(float deg) {
    EditorObject* object = layout.Find(selectedId);
    if (!object) return false;
    PushHistory();
    object->yawDeg = WrapYaw(object->yawDeg + deg);
    if (angleSnapDeg > 0.01f)
        object->yawDeg = WrapYaw(
            std::round(object->yawDeg / angleSnapDeg) *
            angleSnapDeg);
    ghostYawDeg = object->yawDeg;
    status = "ROTATED #" + std::to_string(selectedId) + " " +
             std::to_string(int(object->yawDeg)) + " DEG";
    return true;
}
bool Editor::ScaleSelected(float factor) {
    EditorObject* object = layout.Find(selectedId);
    if (!object) return false;
    PushHistory();
    object->scale = Clamp(object->scale * factor, 0.25f, 4.0f);
    ghostScale = object->scale;
    status = "SCALED #" + std::to_string(selectedId);
    return true;
}
bool Editor::DeleteSelected() {
    if (!layout.Find(selectedId)) return false;
    PushHistory();
    layout.Remove(selectedId);
    status = "DELETED #" + std::to_string(selectedId);
    selectedId = 0;
    return true;
}
int Editor::ClearAll() {
    const int count = int(layout.objects.size());
    if (count == 0) {
        status = "NOTHING TO CLEAR";
        return 0;
    }
    PushHistory();
    layout.objects.clear();
    selectedId = 0;
    brushActive_ = false;
    status = "CLEARED " + std::to_string(count) +
             " OBJECTS - CTRL+Z UNDO";
    return count;
}

} // namespace ne::game
