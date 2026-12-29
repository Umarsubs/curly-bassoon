// model_viewer.h - model viewer mode: inspect a cooked/source
// asset without launching the lobby/match.
//
//   NewEngine --viewer <asset> [--entry <name>] [--out frame.ppm]
//             [--frames N] [--yaw deg] [--pitch deg] [--dist m]
//             [--wireframe] [--bones] [--lod n] [--width px]
//             [--height px]
//
// Assets: .obj, .map, .terrain, .nepack (first model/map/terrain
// entry, or --entry), .ff (first xmodel, or --entry <asset name>).
// Rendering is a small CPU rasteriser (z-buffer, flat shading,
// per-surface colours, wireframe + skeleton overlays, ground
// grid): it runs identically on Windows and headless Linux/CI,
// which is what makes viewer screenshots testable. The orbit
// camera state (yaw/pitch/distance, Frame/Orbit/Zoom) is the same
// state a windowed front-end would drive with mouse input.
#pragma once

#include <assets/pack.h>
#include <assets/texture_compress.h>
#include <core/math.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ne::app {

struct ViewerOptions {
    uint32_t width = 960, height = 720;
    float fovDeg = 45.0f;
    bool wireframe = false;
    bool showBones = false;
    bool showGrid = true;
    int lod = 0;
    int surfaceFilter = -1; // -1 = all surfaces
};

struct ViewerStats {
    std::string name;
    size_t vertices = 0, triangles = 0, surfaces = 0, bones = 0;
    std::vector<std::string> materialNames;
    Bounds bounds{};
    float radius = 0;
    size_t drawnTriangles = 0; // after near-plane clipping, last render
};

class ModelViewer {
public:
    bool LoadModel(std::shared_ptr<assets::ModelData> model,
                   std::string& error);
    bool LoadMap(const assets::MapData& map, std::string& error);
    bool LoadTerrain(const assets::TerrainCookData& terrain,
                     std::string& error);
    // By extension: .obj/.map/.terrain/.nepack/.ff (+ entry name
    // for packs/fastfiles, empty = first suitable asset).
    bool LoadFile(const std::string& path, const std::string& entry,
                  std::string& error);

    bool Loaded() const { return m_model != nullptr; }
    ViewerStats Stats() const;
    const assets::ModelData* Model() const { return m_model.get(); }

    // Orbit camera (Z-up world). Frame() fits the model bounds.
    void Frame();
    void Orbit(float deltaYawDeg, float deltaPitchDeg);
    void Zoom(float factor); // >1 moves closer
    float YawDeg() const { return m_yaw; }
    float PitchDeg() const { return m_pitch; }
    float Distance() const { return m_distance; }
    void SetOrbit(float yawDeg, float pitchDeg, float distance);

    assets::RgbaImage Render(const ViewerOptions& options);

private:
    std::shared_ptr<assets::ModelData> m_model;
    float m_yaw = -35.0f, m_pitch = 18.0f, m_distance = 10.0f;
    size_t m_drawnTriangles = 0;
};

// Write RGBA image as binary PPM (P6) or 24-bit BMP (by extension).
bool WriteImageFile(const assets::RgbaImage& image, const std::string& path,
                    std::string& error);

// CLI entry: argv contains --viewer. Returns process exit code.
// --frames N renders an N-frame turntable (out_000.ppm, ...).
int RunModelViewerCli(int argc, char** argv);
bool WantsModelViewer(int argc, char** argv);

} // namespace ne::app
