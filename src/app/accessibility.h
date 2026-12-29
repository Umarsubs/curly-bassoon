// accessibility.h - colorblind modes, sound-event subtitles,
// remappable keys (model + screen), gamepad aim assist, and the
// settings that persist them. Portable/header-only like ui/ui.h:
// platform/input.h is Win32-only, so bindings here are string codes
// ("W", "Space", "MouseLeft", "Pad:A", "Pad:RT") naming the same
// actions input.h binds; the host translates a code to Key/PadButton
// when applying a remap, and feeds captured codes back in.
//
// Wiring (host side, lobby_app / map_app):
//   * colorblind: pass ColorblindMatrix(mode) to the post pass
//     (ColorblindHlsl() is the shader half) and tint HUD markers
//     with HudPaletteFor(mode) so meaning never rides on red/green.
//   * subtitles: drain SoundEvents, Push() each into SubtitleQueue,
//     draw Lines(localizer) bottom-centre above the health bar.
//   * remap: BuildRemapScreen() nodes fire onClick -> BeginCapture;
//     the next key/pad press goes to Capture(); persist Serialize().
//   * aim assist: gamepad only, after stick look, before firing:
//     apply yaw/pitch deltas and scale stick speed by stickScale.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "../core/engine.h"       // Config
#include "../core/localization.h" // loc::Localizer / StringId
#include "../core/math.h"         // Vec3
#include "../ui/ui.h"             // Node tree for the screens

namespace ne::accessibility {

using loc::Language;
using loc::Localizer;
using loc::StringId;

// =====================================================================
// Colorblind modes
// =====================================================================
enum class ColorblindMode : uint8_t {
    Off, Protanopia, Deuteranopia, Tritanopia, Achromatopsia, Count
};

inline StringId ColorblindNameId(ColorblindMode m) {
    switch (m) {
        case ColorblindMode::Protanopia: return StringId::ColorblindProtan;
        case ColorblindMode::Deuteranopia: return StringId::ColorblindDeutan;
        case ColorblindMode::Tritanopia: return StringId::ColorblindTritan;
        case ColorblindMode::Achromatopsia: return StringId::ColorblindAchroma;
        default: return StringId::ColorblindOff;
    }
}
inline ColorblindMode ParseColorblind(const std::string& s) {
    if (s == "protanopia" || s == "protan") return ColorblindMode::Protanopia;
    if (s == "deuteranopia" || s == "deutan")
        return ColorblindMode::Deuteranopia;
    if (s == "tritanopia" || s == "tritan") return ColorblindMode::Tritanopia;
    if (s == "achromatopsia" || s == "achroma")
        return ColorblindMode::Achromatopsia;
    return ColorblindMode::Off;
}
inline const char* ColorblindCode(ColorblindMode m) {
    switch (m) {
        case ColorblindMode::Protanopia: return "protanopia";
        case ColorblindMode::Deuteranopia: return "deuteranopia";
        case ColorblindMode::Tritanopia: return "tritanopia";
        case ColorblindMode::Achromatopsia: return "achromatopsia";
        default: return "off";
    }
}

// Simulation matrices (Machado et al. severity 1.0, row-major RGB).
// Simulate = "what this player sees"; Correct shifts the colours a
// player would confuse toward hues they can tell apart (daltonize).
struct Mat3 { float m[3][3]; };
inline Mat3 ColorblindMatrix(ColorblindMode mode) {
    switch (mode) {
        case ColorblindMode::Protanopia:
            return {{{0.152f, 1.053f, -0.205f},
                     {0.115f, 0.786f, 0.099f},
                     {-0.004f, -0.048f, 1.052f}}};
        case ColorblindMode::Deuteranopia:
            return {{{0.367f, 0.861f, -0.228f},
                     {0.280f, 0.673f, 0.047f},
                     {-0.012f, 0.043f, 0.969f}}};
        case ColorblindMode::Tritanopia:
            return {{{1.256f, -0.077f, -0.179f},
                     {-0.078f, 0.931f, 0.148f},
                     {0.005f, 0.691f, 0.304f}}};
        case ColorblindMode::Achromatopsia:
            return {{{0.299f, 0.587f, 0.114f},
                     {0.299f, 0.587f, 0.114f},
                     {0.299f, 0.587f, 0.114f}}};
        default:
            return {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    }
}

inline engine::ui::Color ApplyMatrix(const Mat3& m, engine::ui::Color c,
                                     float strength = 1.0f) {
    strength = Clamp(strength, 0.0f, 1.0f);
    const float in[3] = {c.r, c.g, c.b};
    float out[3];
    for (int i = 0; i < 3; ++i)
        out[i] = Clamp(m.m[i][0] * in[0] + m.m[i][1] * in[1] +
                           m.m[i][2] * in[2],
                       0.0f, 1.0f);
    return {Lerp(c.r, out[0], strength), Lerp(c.g, out[1], strength),
            Lerp(c.b, out[2], strength), c.a};
}
// Preview/simulation: how `c` looks to a player with this deficiency.
inline engine::ui::Color SimulateColorblind(ColorblindMode mode,
                                            engine::ui::Color c,
                                            float strength = 1.0f) {
    return ApplyMatrix(ColorblindMatrix(mode), c, strength);
}
// Daltonize: push the part of the colour the player cannot see into
// channels they can, so red vs green markers separate again.
inline engine::ui::Color CorrectColorblind(ColorblindMode mode,
                                           engine::ui::Color c,
                                           float strength = 1.0f) {
    if (mode == ColorblindMode::Off) return c;
    const engine::ui::Color sim = SimulateColorblind(mode, c);
    const float errR = c.r - sim.r, errG = c.g - sim.g, errB = c.b - sim.b;
    engine::ui::Color out = c;
    // Error redistribution (classic daltonize coefficients).
    out.r = Clamp(c.r + (0.0f * errR + 0.7f * errG + 0.7f * errB), 0, 1);
    out.g = Clamp(c.g + (0.7f * errR + 1.0f * errG + 0.0f * errB), 0, 1);
    out.b = Clamp(c.b + (0.7f * errR + 0.0f * errG + 1.0f * errB), 0, 1);
    strength = Clamp(strength, 0.0f, 1.0f);
    return c.lerp(out, strength);
}

// Semantic HUD colours per mode. The filter alone cannot rescue a
// red-enemy/green-teammate scheme, so markers get hues that stay
// distinct under the deficiency (Okabe-Ito inspired). Host tints
// nameplates, ping markers, zone edge and loot rarity from this.
struct HudPalette {
    engine::ui::Color enemy, teammate, zone, danger, loot, neutral;
};
inline HudPalette HudPaletteFor(ColorblindMode mode) {
    using engine::ui::Color;
    switch (mode) {
        case ColorblindMode::Protanopia:
        case ColorblindMode::Deuteranopia:
            // Blue vs orange/amber survive red-green blindness.
            return {Color::hex(0xE69F00), Color::hex(0x0072B2),
                    Color::hex(0x56B4E9), Color::hex(0xF0E442),
                    Color::hex(0xCC79A7), Color::hex(0xFFFFFF)};
        case ColorblindMode::Tritanopia:
            // Red vs cyan/teal survive blue-yellow blindness.
            return {Color::hex(0xD55E00), Color::hex(0x009E73),
                    Color::hex(0xE69F00), Color::hex(0xCC0000),
                    Color::hex(0x0072B2), Color::hex(0xFFFFFF)};
        case ColorblindMode::Achromatopsia:
            // Luminance steps only; pair with shape/icon in the HUD.
            return {Color::hex(0xFFFFFF), Color::hex(0x999999),
                    Color::hex(0xCCCCCC), Color::hex(0xFFFFFF),
                    Color::hex(0x777777), Color::hex(0xBBBBBB)};
        default:
            return {Color::hex(0xE53935), Color::hex(0x43A047),
                    Color::hex(0x1E88E5), Color::hex(0xFB8C00),
                    Color::hex(0xAB47BC), Color::hex(0xFFFFFF)};
    }
}

// Shader half for render/post.h: multiply the tonemapped colour by
// the matrix (upload ColorblindMatrix rows as float3 uniforms, or
// bake mode as an int and branch). Strength blends for partial
// deficiency. Apply AFTER tonemap, before gamma, in display space.
inline const char* ColorblindHlsl() {
    return R"(
cbuffer ColorblindCB : register(b7) {
    float3 cbRow0; float cbStrength;
    float3 cbRow1; float cbPad0;
    float3 cbRow2; float cbPad1;
};
float3 ApplyColorblind(float3 c) {
    float3 sim = float3(dot(cbRow0, c), dot(cbRow1, c), dot(cbRow2, c));
    return saturate(lerp(c, sim, cbStrength));
}
)";
}

// =====================================================================
// Subtitles for sound events
// =====================================================================
// Mirrors app/map_app.h SoundEventType order exactly (host casts).
enum class SoundCue : uint8_t {
    Gunshot, Reload, DryFire, WeaponSwitch, Hitmarker, Hurt, Footstep,
    BotFootstep, ZoneWarning, Pickup, Death, VehicleEnter, VehicleExit,
    VehicleCrash, PlaneJump, ChuteDeploy, Landing, Thunder, Ping,
    Downed, Revive, Airdrop, Explosion, FlashPop, SmokePop, FireIgnite,
    ThrowItem, Bounce, HealUse, DrinkUse, Count
};
inline StringId CueNameId(SoundCue cue) {
    // Cue string ids are contiguous in the same order.
    const int i = int(StringId::CueGunshot) + int(cue);
    return i < int(StringId::CueGunshot) + int(SoundCue::Count)
               ? StringId(i)
               : StringId::CueGunshot;
}
// Caption priority: gunfire/zone/explosions must not be crowded out
// by footsteps. Higher wins a slot when the queue is full.
inline int CuePriority(SoundCue cue) {
    switch (cue) {
        case SoundCue::Gunshot: case SoundCue::Explosion:
        case SoundCue::ZoneWarning: case SoundCue::Hurt:
        case SoundCue::Downed: return 3;
        case SoundCue::Footstep: case SoundCue::BotFootstep:
        case SoundCue::Bounce: case SoundCue::Hitmarker: return 0;
        default: return 1;
    }
}
// The local player's own routine noises are visual already (gun on
// screen); captioning them is noise unless the player opts in.
inline bool CueIsOwnRoutine(SoundCue cue) {
    switch (cue) {
        case SoundCue::Footstep: case SoundCue::Reload:
        case SoundCue::WeaponSwitch: case SoundCue::Pickup:
        case SoundCue::HealUse: case SoundCue::DrinkUse:
        case SoundCue::ThrowItem: case SoundCue::Landing:
            return true;
        default: return false;
    }
}

enum class Direction8 : uint8_t {
    Front, FrontRight, Right, BackRight, Back, BackLeft, Left, FrontLeft
};
inline StringId DirectionNameId(Direction8 d) {
    return StringId(int(StringId::DirFront) + int(d));
}
// Bearing of `to` relative to a listener facing yawDeg (Z-up world,
// forward = (cos,sin), right = (sin,-cos) as in PlayerState).
inline Direction8 Bearing(Vec3 listenerPos, float listenerYawDeg,
                          Vec3 sourcePos) {
    const float y = DegToRad(listenerYawDeg);
    const Vec3 fwd{std::cos(y), std::sin(y), 0};
    const Vec3 right{fwd.y, -fwd.x, 0};
    Vec3 to = sourcePos - listenerPos;
    to.z = 0;
    if (to.Length() < 1e-4f) return Direction8::Front;
    to = to.Normalized();
    float deg = RadToDeg(std::atan2(to.Dot(right), to.Dot(fwd)));
    if (deg < 0) deg += 360.0f; // 0 ahead, 90 right, 180 behind
    return Direction8(int(std::floor((deg + 22.5f) / 45.0f)) % 8);
}
enum class DistanceBand : uint8_t { Near, Mid, Far };
inline DistanceBand BandFor(float meters) {
    return meters < 15.0f ? DistanceBand::Near
           : meters < 60.0f ? DistanceBand::Mid
                            : DistanceBand::Far;
}
inline StringId DistanceNameId(DistanceBand b) {
    return StringId(int(StringId::DistNear) + int(b));
}

struct SubtitleSettings {
    bool enabled = true;       // dialogue/subtitle master switch
    bool soundCaptions = true; // [gunshot - right, far] style lines
    bool ownSounds = false;    // caption own routine noises too
    bool showDirection = true;
    bool showDistance = true;
    float scale = 1.0f;            // 0.75..1.75 of base font size
    float backgroundOpacity = 0.55f;
    int maxLines = 3;
    float holdSec = 2.5f; // how long a line stays after its last hit
    void ClampAll() {
        scale = std::isfinite(scale) ? Clamp(scale, 0.75f, 1.75f) : 1.0f;
        backgroundOpacity = std::isfinite(backgroundOpacity)
                                ? Clamp(backgroundOpacity, 0.0f, 1.0f)
                                : 0.55f;
        maxLines = std::clamp(maxLines, 1, 6);
        holdSec = std::isfinite(holdSec) ? Clamp(holdSec, 0.5f, 8.0f)
                                         : 2.5f;
    }
};

struct SubtitleLine {
    SoundCue cue = SoundCue::Gunshot;
    Direction8 direction = Direction8::Front;
    DistanceBand band = DistanceBand::Near;
    bool local = false;   // own sound: no direction/distance shown
    int repeats = 1;      // merged repeats (auto fire -> one line)
    double expiresAt = 0; // seconds, caller's clock
    int priority = 1;
};

// Merging caption queue: the same cue re-triggering inside the hold
// window refreshes one line (with a repeat count) instead of
// scrolling three "[gunshot]" rows; a full queue evicts the lowest
// priority, then oldest, line. Lines render oldest-first.
class SubtitleQueue {
public:
    SubtitleSettings settings;

    // Returns true when a line was shown/refreshed.
    bool Push(SoundCue cue, Vec3 listenerPos, float listenerYawDeg,
              Vec3 sourcePos, bool local, float volume, double nowSec) {
        if (!settings.enabled || !settings.soundCaptions) return false;
        if (local && !settings.ownSounds && CueIsOwnRoutine(cue))
            return false;
        if (volume < 0.05f) return false; // inaudible: not captioned
        settings.ClampAll();
        for (auto& line : lines_) {
            if (line.cue == cue && line.local == local) {
                line.direction = Bearing(listenerPos, listenerYawDeg,
                                         sourcePos);
                line.band = BandFor((sourcePos - listenerPos).Length());
                line.repeats = std::min(line.repeats + 1, 99);
                line.expiresAt = nowSec + settings.holdSec;
                return true;
            }
        }
        SubtitleLine line;
        line.cue = cue;
        line.local = local;
        line.direction = Bearing(listenerPos, listenerYawDeg, sourcePos);
        line.band = BandFor((sourcePos - listenerPos).Length());
        line.expiresAt = nowSec + settings.holdSec;
        line.priority = CuePriority(cue);
        if (int(lines_.size()) >= settings.maxLines) {
            // Evict lowest priority (oldest on tie) if we outrank it.
            size_t worst = 0;
            for (size_t i = 1; i < lines_.size(); ++i)
                if (lines_[i].priority < lines_[worst].priority) worst = i;
            if (line.priority < lines_[worst].priority) return false;
            lines_.erase(lines_.begin() + int(worst));
        }
        lines_.push_back(line);
        return true;
    }
    void Tick(double nowSec) {
        lines_.erase(std::remove_if(lines_.begin(), lines_.end(),
                                     [&](const SubtitleLine& l) {
                                         return nowSec >= l.expiresAt;
                                     }),
                     lines_.end());
    }
    void Clear() { lines_.clear(); }
    const std::vector<SubtitleLine>& Lines() const { return lines_; }

    // "[gunshot · right, far]" / "[reloading]" / "[gunshot x12 · left]"
    std::vector<std::string> Render(const Localizer& loc) const {
        std::vector<std::string> out;
        for (const auto& line : lines_) {
            std::string s = "[" + loc.Get(CueNameId(line.cue));
            if (line.repeats > 1)
                s += " x" + std::to_string(line.repeats);
            if (!line.local &&
                (settings.showDirection || settings.showDistance)) {
                s += " \xC2\xB7 "; // middle dot
                bool first = true;
                if (settings.showDirection) {
                    s += loc.Get(DirectionNameId(line.direction));
                    first = false;
                }
                if (settings.showDistance) {
                    if (!first) s += ", ";
                    s += loc.Get(DistanceNameId(line.band));
                }
            }
            s += "]";
            out.push_back(std::move(s));
        }
        return out;
    }

private:
    std::vector<SubtitleLine> lines_;
};

// =====================================================================
// Remappable keys
// =====================================================================
// One row per action in platform/input.h BindDefaults(). primary is
// keyboard/mouse, secondary is gamepad (or a second key). An empty
// code means unbound. Codes are stable config text, never localized.
struct KeyBinding {
    std::string action;   // input.h action name, e.g. "jump"
    StringId label;       // localized row label
    std::string primary;  // "Space", "MouseLeft", ...
    std::string secondary; // "Pad:A", "Pad:RT", ...
    bool essential = false; // unbinding warns (move/fire/menu...)
};

inline std::vector<KeyBinding> DefaultBindings() {
    using S = StringId;
    return {
        {"move_forward", S::ActMoveForward, "W", "Pad:LY+", true},
        {"move_back", S::ActMoveBack, "S", "Pad:LY-", true},
        {"move_left", S::ActMoveLeft, "A", "Pad:LX-", true},
        {"move_right", S::ActMoveRight, "D", "Pad:LX+", true},
        {"jump", S::ActJump, "Space", "Pad:A", true},
        {"sprint", S::ActSprint, "Shift", "Pad:LStick", false},
        {"crouch", S::ActCrouch, "Ctrl", "Pad:B", false},
        {"fire", S::ActFire, "MouseLeft", "Pad:RT", true},
        {"aim", S::ActAim, "MouseRight", "Pad:LT", true},
        {"reload", S::ActReload, "R", "Pad:X", false},
        {"weapon_1", S::ActWeapon1, "Num1", "Pad:DLeft", false},
        {"weapon_2", S::ActWeapon2, "Num2", "Pad:DUp", false},
        {"weapon_3", S::ActWeapon3, "Num3", "Pad:DRight", false},
        {"throwable", S::ActThrowable, "Num4", "", false},
        {"heal", S::ActHeal, "Num5", "", false},
        {"drink", S::ActDrink, "Num6", "", false},
        {"fire_mode", S::ActFireMode, "B", "Pad:DDown", false},
        {"interact", S::ActInteract, "E", "Pad:X", true},
        {"vehicle", S::ActVehicle, "F", "Pad:Y", false},
        {"menu", S::ActMenu, "Escape", "Pad:Start", true},
        {"ping", S::ActPing, "MouseMiddle", "Pad:RB", false},
        {"voice_ptt", S::ActVoice, "V", "Pad:LB", false},
    };
}

// Codes the host can actually produce (platform::Key names, mouse,
// PadButton names, triggers/stick directions as Pad:RT / Pad:LY+).
inline bool IsKnownKeyCode(const std::string& code) {
    if (code.size() == 1 && code[0] >= 'A' && code[0] <= 'Z') return true;
    static const char* kCodes[] = {
        "Num0","Num1","Num2","Num3","Num4","Num5","Num6","Num7","Num8",
        "Num9","Escape","Tab","CapsLock","Shift","Ctrl","Alt","Space",
        "Enter","Backspace","Left","Right","Up","Down","Home","End",
        "PageUp","PageDown","Insert","Delete",
        "F1","F2","F3","F4","F5","F6","F7","F8","F9","F10","F11","F12",
        "MouseLeft","MouseRight","MouseMiddle","Mouse4","Mouse5",
        "Pad:A","Pad:B","Pad:X","Pad:Y","Pad:LB","Pad:RB","Pad:Back",
        "Pad:Start","Pad:LStick","Pad:RStick","Pad:DUp","Pad:DDown",
        "Pad:DLeft","Pad:DRight","Pad:LT","Pad:RT",
        "Pad:LX+","Pad:LX-","Pad:LY+","Pad:LY-",
        "Pad:RX+","Pad:RX-","Pad:RY+","Pad:RY-",
    };
    for (const char* c : kCodes)
        if (code == c) return true;
    return false;
}
// Display form: pad codes lose the prefix ("Pad:A" -> "A (pad)" is
// the host's icon job; here just the button name), keys as-is.
inline std::string KeyCodeLabel(const std::string& code) {
    if (code.empty()) return "-";
    if (code.rfind("Pad:", 0) == 0) return code.substr(4);
    return code;
}

enum class ConflictPolicy : uint8_t {
    Reject, // keep both old bindings, report the conflict
    Swap,   // the other action takes this action's old code
    Steal,  // the other action is left unbound on that slot
};
enum class CaptureResult : uint8_t {
    Applied, Cancelled, Conflict, UnknownCode, NotCapturing
};

// Remap screen state: which row is waiting for a press, and what to
// do when the pressed code already belongs to another action.
// Note the defaults intentionally share Pad:X (reload/interact, tap
// vs hold in input.h); conflict handling only fires on a NEW capture,
// and Validate() reports pre-existing shares as warnings, not errors.
class RemapState {
public:
    std::vector<KeyBinding> bindings = DefaultBindings();
    ConflictPolicy policy = ConflictPolicy::Swap;

    const KeyBinding* Find(const std::string& action) const {
        for (const auto& b : bindings)
            if (b.action == action) return &b;
        return nullptr;
    }
    bool Capturing() const { return !captureAction_.empty(); }
    const std::string& CaptureAction() const { return captureAction_; }
    int CaptureSlot() const { return captureSlot_; } // 0 prim, 1 sec
    // Action that already owns `code` (excluding the capture target's
    // own slot), "" when free.
    std::string ConflictWith(const std::string& code) const {
        for (const auto& b : bindings) {
            if (b.action == captureAction_) continue;
            if (b.primary == code || b.secondary == code) return b.action;
        }
        return "";
    }

    void BeginCapture(const std::string& action, int slot = 0) {
        if (!Find(action)) return;
        captureAction_ = action;
        captureSlot_ = slot == 1 ? 1 : 0;
    }
    void CancelCapture() { captureAction_.clear(); }

    // Feed the next pressed code. Escape cancels unless the player is
    // deliberately binding the menu action itself.
    CaptureResult Capture(const std::string& code) {
        if (!Capturing()) return CaptureResult::NotCapturing;
        if (code == "Escape" && captureAction_ != "menu") {
            CancelCapture();
            return CaptureResult::Cancelled;
        }
        if (!IsKnownKeyCode(code)) return CaptureResult::UnknownCode;
        KeyBinding* target = nullptr;
        for (auto& b : bindings)
            if (b.action == captureAction_) target = &b;
        if (!target) { CancelCapture(); return CaptureResult::NotCapturing; }
        std::string& slot =
            captureSlot_ == 0 ? target->primary : target->secondary;
        const std::string old = slot;
        // Same action's other slot holding it: just move it over.
        std::string& other =
            captureSlot_ == 0 ? target->secondary : target->primary;
        if (other == code) other.clear();
        const std::string conflict = ConflictWith(code);
        if (!conflict.empty()) {
            if (policy == ConflictPolicy::Reject)
                return CaptureResult::Conflict; // stay capturing
            for (auto& b : bindings) {
                if (b.action != conflict) continue;
                if (b.primary == code)
                    b.primary = policy == ConflictPolicy::Swap ? old : "";
                if (b.secondary == code)
                    b.secondary = policy == ConflictPolicy::Swap ? old : "";
            }
        }
        slot = code;
        CancelCapture();
        return CaptureResult::Applied;
    }

    bool Unbind(const std::string& action, int slot) {
        for (auto& b : bindings)
            if (b.action == action) {
                (slot == 1 ? b.secondary : b.primary).clear();
                return true;
            }
        return false;
    }
    void ResetDefaults() {
        bindings = DefaultBindings();
        CancelCapture();
    }
    // Problems worth showing the player: essential action fully
    // unbound, unknown code. Shared codes are warnings (see above).
    std::vector<std::string> Validate() const {
        std::vector<std::string> problems;
        for (const auto& b : bindings) {
            if (b.essential && b.primary.empty() && b.secondary.empty())
                problems.push_back("unbound essential: " + b.action);
            for (const std::string& code : {b.primary, b.secondary})
                if (!code.empty() && !IsKnownKeyCode(code))
                    problems.push_back("unknown code " + code + " on " +
                                       b.action);
        }
        return problems;
    }

    // Config text, one line per action: bind.jump=Space|Pad:A
    std::string Serialize() const {
        std::string out;
        for (const auto& b : bindings) {
            out += "bind." + b.action + "=" + b.primary + "|" +
                   b.secondary + "\n";
        }
        return out;
    }
    // Apply serialized lines over the current table; unknown actions
    // / codes are skipped and counted in *skipped when given.
    int Deserialize(const std::string& text, int* skipped = nullptr) {
        int applied = 0;
        size_t pos = 0;
        while (pos <= text.size()) {
            const size_t eol = text.find('\n', pos);
            std::string line = text.substr(
                pos, eol == std::string::npos ? std::string::npos
                                              : eol - pos);
            pos = eol == std::string::npos ? text.size() + 1 : eol + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("bind.", 0) != 0) continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string action = line.substr(5, eq - 5);
            const std::string rest = line.substr(eq + 1);
            const size_t bar = rest.find('|');
            const std::string prim = rest.substr(0, bar);
            const std::string sec =
                bar == std::string::npos ? "" : rest.substr(bar + 1);
            bool done = false;
            for (auto& b : bindings) {
                if (b.action != action) continue;
                if ((!prim.empty() && !IsKnownKeyCode(prim)) ||
                    (!sec.empty() && !IsKnownKeyCode(sec)))
                    break;
                b.primary = prim;
                b.secondary = sec;
                done = true;
            }
            if (done) ++applied;
            else if (skipped) ++*skipped;
        }
        return applied;
    }
    void Store(Config& cfg) const {
        for (const auto& b : bindings)
            cfg.Set("bind." + b.action, b.primary + "|" + b.secondary,
                    true);
    }
    void Load(const Config& cfg) {
        for (auto& b : bindings) {
            const std::string v = cfg.Get("bind." + b.action);
            if (v.empty()) continue;
            const size_t bar = v.find('|');
            const std::string prim = v.substr(0, bar);
            const std::string sec =
                bar == std::string::npos ? "" : v.substr(bar + 1);
            if ((!prim.empty() && !IsKnownKeyCode(prim)) ||
                (!sec.empty() && !IsKnownKeyCode(sec)))
                continue; // hand-edited garbage keeps the default
            b.primary = prim;
            b.secondary = sec;
        }
    }

private:
    std::string captureAction_;
    int captureSlot_ = 0;
};

// =====================================================================
// Gamepad aim assist
// =====================================================================
enum class InputDevice : uint8_t { MouseKeyboard, Gamepad };

struct AimAssistSettings {
    bool enabled = true;
    float strength = 0.6f;        // 0..1 master scale
    float snapAngleDeg = 6.0f;    // ADS press snaps inside this cone
    float snapFraction = 0.65f;   // of the angle to target, per press
    float magnetismDegPerSec = 14.0f; // rotational pull while aiming
    float slowdownAngleDeg = 5.0f;    // friction cone around target
    float slowdownScale = 0.45f;      // stick speed inside the cone
    float maxRange = 120.0f;          // metres
    float projectileSpeed = 0.0f;     // 0 = hitscan, no lead
    void ClampAll() {
        auto finite = [](float v, float lo, float hi, float fb) {
            return std::isfinite(v) ? Clamp(v, lo, hi) : fb;
        };
        strength = finite(strength, 0.0f, 1.0f, 0.6f);
        snapAngleDeg = finite(snapAngleDeg, 0.0f, 20.0f, 6.0f);
        snapFraction = finite(snapFraction, 0.0f, 1.0f, 0.65f);
        magnetismDegPerSec = finite(magnetismDegPerSec, 0.0f, 60.0f, 14.0f);
        slowdownAngleDeg = finite(slowdownAngleDeg, 0.0f, 20.0f, 5.0f);
        slowdownScale = finite(slowdownScale, 0.1f, 1.0f, 0.45f);
        maxRange = finite(maxRange, 1.0f, 500.0f, 120.0f);
        projectileSpeed = finite(projectileSpeed, 0.0f, 2000.0f, 0.0f);
    }
};

struct AimTarget {
    Vec3 position;      // aim point (chest/head), world
    Vec3 velocity;
    float radius = 0.35f; // capsule radius, metres
    bool visible = true;  // host line-of-sight result
    bool hostile = true;  // never assist onto teammates
};

struct AimAssistResult {
    float yawDeltaDeg = 0, pitchDeltaDeg = 0; // add to view angles
    float stickScale = 1.0f; // multiply stick look speed by this
    int targetIndex = -1;
    bool snapped = false;
};

inline float WrapAngleDeg(float deg) {
    while (deg > 180.0f) deg -= 360.0f;
    while (deg <= -180.0f) deg += 360.0f;
    return deg;
}

// One frame of assist. Mouse/keyboard always gets a no-op (assist is
// a pad-only accessibility aid, and ranked fairness depends on it).
// Snap fires only on the ADS press edge; magnetism pulls only while
// the player is actively pushing the stick toward the target, so it
// never fights a deliberate flick away.
inline AimAssistResult ComputeAimAssist(
    InputDevice device, Vec3 eye, float yawDeg, float pitchDeg,
    float stickX, float stickY, bool adsHeld, bool adsJustPressed,
    float dt, const std::vector<AimTarget>& targets,
    AimAssistSettings settings) {
    AimAssistResult result;
    settings.ClampAll();
    if (device != InputDevice::Gamepad || !settings.enabled ||
        settings.strength <= 0.0f || dt <= 0.0f)
        return result;

    // Best target: smallest angle outside its own angular radius.
    int best = -1;
    float bestScore = 1e9f, bestYaw = 0, bestPitch = 0, bestAngle = 0;
    for (size_t i = 0; i < targets.size(); ++i) {
        const AimTarget& t = targets[i];
        if (!t.visible || !t.hostile) continue;
        Vec3 aim = t.position;
        const float dist = (aim - eye).Length();
        if (dist < 0.5f || dist > settings.maxRange) continue;
        if (settings.projectileSpeed > 0.0f)
            aim = aim + t.velocity * (dist / settings.projectileSpeed);
        const Vec3 to = aim - eye;
        const float wantYaw = RadToDeg(std::atan2(to.y, to.x));
        const float wantPitch =
            RadToDeg(std::atan2(to.z, std::sqrt(to.x * to.x + to.y * to.y)));
        const float dYaw = WrapAngleDeg(wantYaw - yawDeg);
        const float dPitch = wantPitch - pitchDeg;
        const float angle = std::sqrt(dYaw * dYaw + dPitch * dPitch);
        const float angularRadius =
            RadToDeg(std::atan2(std::max(0.0f, t.radius), dist));
        const float score = std::max(0.0f, angle - angularRadius);
        if (score < bestScore) {
            bestScore = score;
            best = int(i);
            bestYaw = dYaw;
            bestPitch = dPitch;
            bestAngle = angle;
        }
    }
    if (best < 0) return result;
    result.targetIndex = best;

    // Friction: slow the stick near the target so small pushes land.
    if (bestScore < settings.slowdownAngleDeg) {
        const float t = 1.0f - bestScore / std::max(0.01f, settings.slowdownAngleDeg);
        result.stickScale =
            Lerp(1.0f, settings.slowdownScale,
                 t * settings.strength);
    }

    if (adsJustPressed && bestScore <= settings.snapAngleDeg) {
        const float f = settings.snapFraction * settings.strength;
        result.yawDeltaDeg = bestYaw * f;
        result.pitchDeltaDeg = bestPitch * f;
        result.snapped = true;
        return result;
    }

    // Rotational magnetism while ADS and pushing toward the target.
    // Stick right = yaw decreases in this engine's convention
    // (forward=(cos,sin), right=(sin,-cos)): pushing right turns
    // toward -yaw. Pushing up (stickY>0) raises pitch.
    const float stickMag = std::sqrt(stickX * stickX + stickY * stickY);
    if (adsHeld && stickMag > 0.15f && bestAngle > 0.05f &&
        bestScore <= settings.snapAngleDeg * 1.5f) {
        const float toward = (-stickX * bestYaw + stickY * bestPitch) /
                             (stickMag * bestAngle);
        if (toward > 0.0f) {
            const float pull = std::min(
                bestAngle, settings.magnetismDegPerSec *
                               settings.strength * toward * dt);
            result.yawDeltaDeg = bestYaw / bestAngle * pull;
            result.pitchDeltaDeg = bestPitch / bestAngle * pull;
        }
    }
    return result;
}

// =====================================================================
// Aggregate settings + persistence (Config keys a11y.* / ui.language)
// =====================================================================
struct AccessibilitySettings {
    Language language = Language::English;
    ColorblindMode colorblind = ColorblindMode::Off;
    float colorblindStrength = 1.0f;
    SubtitleSettings subtitles;
    AimAssistSettings aimAssist;

    void ClampAll() {
        if (int(language) >= int(Language::Count))
            language = Language::English;
        if (int(colorblind) >= int(ColorblindMode::Count))
            colorblind = ColorblindMode::Off;
        colorblindStrength = std::isfinite(colorblindStrength)
                                 ? Clamp(colorblindStrength, 0.0f, 1.0f)
                                 : 1.0f;
        subtitles.ClampAll();
        aimAssist.ClampAll();
    }
    void Load(const Config& cfg) {
        language = loc::ParseLanguage(
            cfg.Get("ui.language", loc::LanguageCode(language)));
        colorblind = ParseColorblind(cfg.Get("a11y.colorblind", "off"));
        colorblindStrength =
            cfg.GetFloat("a11y.colorblindStrength", colorblindStrength);
        subtitles.enabled = cfg.GetBool("a11y.subtitles", subtitles.enabled);
        subtitles.soundCaptions =
            cfg.GetBool("a11y.soundCaptions", subtitles.soundCaptions);
        subtitles.ownSounds =
            cfg.GetBool("a11y.ownSounds", subtitles.ownSounds);
        subtitles.showDirection =
            cfg.GetBool("a11y.subtitleDirection", subtitles.showDirection);
        subtitles.showDistance =
            cfg.GetBool("a11y.subtitleDistance", subtitles.showDistance);
        subtitles.scale = cfg.GetFloat("a11y.subtitleScale", subtitles.scale);
        subtitles.backgroundOpacity = cfg.GetFloat(
            "a11y.subtitleBg", subtitles.backgroundOpacity);
        subtitles.maxLines =
            cfg.GetInt("a11y.subtitleLines", subtitles.maxLines);
        aimAssist.enabled = cfg.GetBool("a11y.aimAssist", aimAssist.enabled);
        aimAssist.strength =
            cfg.GetFloat("a11y.aimAssistStrength", aimAssist.strength);
        ClampAll();
    }
    void Store(Config& cfg) const {
        AccessibilitySettings s = *this;
        s.ClampAll();
        cfg.Set("ui.language", loc::LanguageCode(s.language), true);
        cfg.Set("a11y.colorblind", ColorblindCode(s.colorblind), true);
        cfg.Set("a11y.colorblindStrength",
                std::to_string(s.colorblindStrength), true);
        cfg.Set("a11y.subtitles", s.subtitles.enabled ? "1" : "0", true);
        cfg.Set("a11y.soundCaptions",
                s.subtitles.soundCaptions ? "1" : "0", true);
        cfg.Set("a11y.ownSounds", s.subtitles.ownSounds ? "1" : "0", true);
        cfg.Set("a11y.subtitleDirection",
                s.subtitles.showDirection ? "1" : "0", true);
        cfg.Set("a11y.subtitleDistance",
                s.subtitles.showDistance ? "1" : "0", true);
        cfg.Set("a11y.subtitleScale", std::to_string(s.subtitles.scale),
                true);
        cfg.Set("a11y.subtitleBg",
                std::to_string(s.subtitles.backgroundOpacity), true);
        cfg.Set("a11y.subtitleLines",
                std::to_string(s.subtitles.maxLines), true);
        cfg.Set("a11y.aimAssist", s.aimAssist.enabled ? "1" : "0", true);
        cfg.Set("a11y.aimAssistStrength",
                std::to_string(s.aimAssist.strength), true);
    }
};

// =====================================================================
// Screens (ui::Node trees; host owns input + persistence)
// =====================================================================
namespace detail {
inline engine::ui::Node::Ptr MakeLabel(const std::string& id,
                                       const std::string& text,
                                       float fontSize,
                                       engine::ui::TextAlign align) {
    auto n = engine::ui::Node::make(id);
    n->text = text;
    n->style.fontSize = fontSize;
    n->style.textAlign = align;
    n->style.textColor = engine::ui::kWhite;
    return n;
}
inline engine::ui::Node::Ptr MakeButton(
    const std::string& id, const std::string& text,
    engine::ui::Node::Callback onClick) {
    auto n = engine::ui::Node::make(id);
    n->text = text;
    n->focusable = true;
    n->style.fontSize = 17.0f;
    n->style.textAlign = engine::ui::TextAlign::Center;
    n->style.textColor = engine::ui::kWhite;
    n->style.background = engine::ui::Color::hex(0x1c2128, 0.85f);
    n->style.hoverBackground = engine::ui::Color::hex(0x2b333f, 0.95f);
    n->style.borderColor = engine::ui::Color::hex(0x3a4353);
    n->style.borderWidth = 1.0f;
    n->onClick = std::move(onClick);
    return n;
}
} // namespace detail

// Remappable-keys screen: one row per action (label | primary |
// secondary), a Reset Defaults button, and a "press a key" prompt on
// the capturing row. Clicking a binding cell calls onCapture(action,
// slot); the host then feeds the next press to RemapState::Capture
// and rebuilds. RTL languages right-align labels (the row order
// itself is the layout engine's; text alignment carries direction).
inline engine::ui::Node::Ptr BuildRemapScreen(
    const Localizer& loc, const RemapState& remap,
    const std::function<void(const std::string&, int)>& onCapture,
    const std::function<void()>& onReset) {
    using namespace engine::ui;
    const TextAlign start = loc::StartAlign(loc.language);
    auto root = Node::make("remap_screen");
    root->anchor = Anchor::Center;
    root->size = {760, 0};
    root->layout = Layout::Column;
    root->padding = Edges(22);
    root->spacing = 6.0f;
    root->style.background = engine::ui::Color::hex(0x11151b, 0.92f);
    root->add(detail::MakeLabel("remap_title", loc.Get(StringId::RemapKeys),
                                28.0f, start));
    for (const auto& b : remap.bindings) {
        auto row = Node::make("remap_" + b.action);
        row->layout = Layout::Row;
        row->spacing = 10.0f;
        row->align = Align::Center;
        auto label = detail::MakeLabel("remap_" + b.action + "_label",
                                       loc.Get(b.label), 17.0f, start);
        label->size = {300, 0};
        row->add(label);
        for (int slot = 0; slot < 2; ++slot) {
            const bool capturing = remap.Capturing() &&
                                   remap.CaptureAction() == b.action &&
                                   remap.CaptureSlot() == slot;
            const std::string text =
                capturing ? loc.Get(StringId::PressKey)
                          : KeyCodeLabel(slot == 0 ? b.primary
                                                   : b.secondary);
            auto cell = detail::MakeButton(
                "remap_" + b.action + (slot == 0 ? "_primary"
                                                 : "_secondary"),
                text, [onCapture, action = b.action, slot](Node&) {
                    if (onCapture) onCapture(action, slot);
                });
            cell->size = {190, 34};
            if (capturing)
                cell->style.background = engine::ui::Color::hex(0x8a6d1a, 0.95f);
            row->add(cell);
        }
        root->add(row);
    }
    auto reset = detail::MakeButton(
        "remap_reset", loc.Get(StringId::ResetDefaults),
        [onReset](Node&) { if (onReset) onReset(); });
    reset->size = {240, 38};
    root->add(reset);
    return root;
}

// Accessibility settings screen: value rows the host cycles with
// onCycle(rowId, dir). Row ids: language, colorblind, subtitles,
// sound_captions, subtitle_size, aim_assist, aim_strength, remap
// (remap row is a button opening BuildRemapScreen).
inline engine::ui::Node::Ptr BuildAccessibilityScreen(
    const Localizer& loc, const AccessibilitySettings& s,
    const std::function<void(const std::string&, int)>& onCycle) {
    using namespace engine::ui;
    const TextAlign start = loc::StartAlign(loc.language);
    auto root = Node::make("a11y_screen");
    root->anchor = Anchor::Center;
    root->size = {680, 0};
    root->layout = Layout::Column;
    root->padding = Edges(22);
    root->spacing = 8.0f;
    root->style.background = engine::ui::Color::hex(0x11151b, 0.92f);
    root->add(detail::MakeLabel("a11y_title",
                                loc.Get(StringId::Accessibility), 28.0f,
                                start));
    auto onOff = [&](bool v) {
        return loc.Get(v ? StringId::On : StringId::Off);
    };
    auto pct = [](float v) {
        return std::to_string(int(std::lround(v * 100.0f))) + "%";
    };
    struct Row { const char* id; StringId label; std::string value; };
    const Row rows[] = {
        {"language", StringId::Language,
         loc::LanguageNativeName(s.language)},
        {"colorblind", StringId::Colorblind,
         loc.Get(ColorblindNameId(s.colorblind))},
        {"subtitles", StringId::Subtitles, onOff(s.subtitles.enabled)},
        {"sound_captions", StringId::SoundCaptions,
         onOff(s.subtitles.soundCaptions)},
        {"subtitle_size", StringId::SubtitleSize, pct(s.subtitles.scale)},
        {"aim_assist", StringId::AimAssist, onOff(s.aimAssist.enabled)},
        {"aim_strength", StringId::AimAssistStrength,
         pct(s.aimAssist.strength)},
    };
    for (const auto& r : rows) {
        auto row = Node::make(std::string("a11y_") + r.id);
        row->layout = Layout::Row;
        row->spacing = 10.0f;
        row->align = Align::Center;
        auto label = detail::MakeLabel(std::string("a11y_") + r.id + "_label",
                                       loc.Get(r.label), 17.0f, start);
        label->size = {320, 0};
        row->add(label);
        for (int dir : {-1, 1}) {
            auto btn = detail::MakeButton(
                std::string("a11y_") + r.id + (dir < 0 ? "_down" : "_up"),
                dir < 0 ? "<" : ">",
                [onCycle, id = std::string(r.id), dir](Node&) {
                    if (onCycle) onCycle(id, dir);
                });
            btn->size = {44, 34};
            row->add(btn);
            if (dir < 0) {
                auto value = detail::MakeLabel(
                    std::string("a11y_") + r.id + "_value", r.value, 17.0f,
                    TextAlign::Center);
                value->size = {200, 0};
                row->add(value);
            }
        }
        root->add(row);
    }
    auto remap = detail::MakeButton(
        "a11y_remap", loc.Get(StringId::RemapKeys),
        [onCycle](Node&) { if (onCycle) onCycle("remap", 0); });
    remap->size = {300, 38};
    root->add(remap);
    return root;
}

} // namespace ne::accessibility
