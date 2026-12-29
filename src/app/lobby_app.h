// lobby_app.h - the lobby application: window + DX11 scene renderer +
// lobby state, wired together. This is the first runnable screen of
// the engine: PUBG-style showcase (character centre, menu column,
// player plate) with a procedural placeholder character until real
// xmodel assets are loaded through the fastfile path.
//
// The header is platform-independent (pimpl); the Win32/DX11 body
// lives in lobby_app.cpp under _WIN32. On other platforms Run()
// falls back to a headless lobby tick loop so the state machine and
// UI construction still execute (used by CI / syntax checks).
//
// Also exposed here, because they are pure data transforms with no
// renderer dependency and are worth testing headless:
//   - procedural placeholder geometry (skinned body from a Skeleton,
//     rigid head, ground disc) in engine Z-up centimetre space;
//   - a procedural idle-sway AnimClip for that skeleton;
//   - conversion of a ui::DrawList into flat coloured quads
//     (rects, borders, clip, and text via a tiny 5x7 bitmap font),
//     which the renderer uploads as UiQuad batches.
#pragma once

#include <cstdint>
#include <string>
#include <memory>
#include <vector>

#include "../anim/character.h"
#include "../core/frame_stats.h"
#include "../lobby/cosmetics.h"
#include "../ui/font.h"
#include "../ui/ui.h"

namespace ne::app {

// ---- procedural geometry (Z-up, centimetres, RH winding) --------------

struct GeoVertex {
    float pos[3] = {0, 0, 0};
    float normal[3] = {0, 0, 1};
    float uv[2] = {0, 0};
};

struct SkinnedGeoVertex {
    float pos[3] = {0, 0, 0};
    float normal[3] = {0, 0, 1};
    float uv[2] = {0, 0};
    float tangent[4] = {1, 0, 0, 1};
    uint8_t boneIndex[4] = {0, 0, 0, 0};
    float boneWeight[4] = {1, 0, 0, 0};
};

template <typename V>
struct GeoMesh {
    std::vector<V> vertices;
    std::vector<uint32_t> indices;
    Bounds bounds{}; // local space, for culling/framing
    bool empty() const { return vertices.empty() || indices.empty(); }
};

// Mannequin body: tapered prisms along every bone segment plus joint
// spheres, skinned to the skeleton (joint rings blend parent/child).
// Head bone segment is skipped; the head is a rigid attachment.
GeoMesh<SkinnedGeoVertex> BuildPlaceholderBody(const Skeleton& skeleton);

// Rigid head (+ helmet cap) in J_Spine4 local space, matching
// Character::SetupLobbyShowcase's head attachment bone.
GeoMesh<GeoVertex> BuildPlaceholderHead();

// Flat disc in the XY plane at z = 0, normal +Z (showcase podium).
GeoMesh<GeoVertex> BuildGroundDisc(float radius, int segments = 48);

// Looping idle: pelvis bob, spine breathing/sway, arm swing, head
// look. Tracks are keyed by bone name; missing bones are skipped by
// the clip sampler, so this also drives a partial skeleton.
AnimClip MakeIdleSwayClip(const Skeleton& skeleton);

// ---- procedural cosmetics (J_Spine4 local space, centimetres) --------
// Helmet/backpack/outfit part variants matching CosmeticLook styles
// (lobby/cosmetics.h). Each component has a main mesh (part colour)
// and an accent mesh (trim colour); rigid attachments on J_Spine4,
// so they ride the idle/emote pose on placeholder and fastfile
// bodies alike.
GeoMesh<GeoVertex> BuildHelmetMesh(int style);
GeoMesh<GeoVertex> BuildHelmetAccentMesh(int style);
GeoMesh<GeoVertex> BuildBackpackMesh(int style);
GeoMesh<GeoVertex> BuildBackpackAccentMesh(int style);
GeoMesh<GeoVertex> BuildOutfitMesh(int style);
GeoMesh<GeoVertex> BuildOutfitAccentMesh(int style);

// Skeletal emote clip (wave/dance/sit) for the showcase skeleton.
// Wave plays once, dance loops, sit eases in and holds.
AnimClip MakeEmoteClip(const Skeleton& skeleton,
                       engine::lobby::EmoteKind kind);

// ---- UI draw list -> quads ---------------------------------------------

struct Quad {
    float x = 0, y = 0, w = 0, h = 0; // pixels/virtual units, top-left
    float color[4] = {1, 1, 1, 1};
    float uv[4] = {0, 0, 1, 1}; // u0 v0 u1 v1 into the SDF atlas
    bool sdf = false;           // true: sample font atlas with SDF shader
};

// Flatten a draw list into quads. Rect/Image become one quad
// (images are untextured placeholders until a texture atlas lands),
// borders become four edge quads, ClipPush/Pop intersect everything
// emitted inside them, and ModelViewport emits nothing (the 3D scene
// is already behind the UI; a fullscreen backdrop rect in front of a
// ModelViewport is dropped for the same reason). Text uses the real
// SDF font renderer (ui/font.h, shaped Urdu/Arabic included) when
// `text` is ready; otherwise the 5x7 bitmap fallback (ASCII only).
std::vector<Quad> DrawListToQuads(const engine::ui::DrawList& list,
                                  float viewportW, float viewportH,
                                  font::TextRenderer* text = nullptr);

// F4 frame-stats overlay (FPS / frame ms / avg / p95 / 1% low /
// draw calls / triangles, plus a frame-time bar graph) as quads in
// output-pixel coordinates, top-left. extra is the caller's
// resolution/quality summary line. Empty when tracker is hidden.
std::vector<Quad> FrameStatsQuads(const FrameStatsTracker& tracker,
                                  const std::string& extra);
// Multi-line variant (quality summary + renderer perf lines).
std::vector<Quad> FrameStatsQuads(
    const FrameStatsTracker& tracker,
    const std::vector<std::string>& extraLines,
    font::TextRenderer* text = nullptr);

// ---- application ---------------------------------------------------------

struct LobbyAppDesc {
    uint32_t width = 1600;
    uint32_t height = 900;
    bool fullscreen = false;
    bool vsync = true;
    // Headless fallback: number of lobby ticks to run before exiting
    // (0 = run until quit; only meaningful without a window).
    int headlessTicks = 0;
};

class LobbyApp {
public:
    LobbyApp();
    ~LobbyApp();
    LobbyApp(const LobbyApp&) = delete;
    LobbyApp& operator=(const LobbyApp&) = delete;

    // Blocks until the user quits (window close / Quit button).
    // Returns a process exit code: 0 clean, 1 init failure.
    int Run(int argc, char** argv, const LobbyAppDesc& desc = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ne::app
