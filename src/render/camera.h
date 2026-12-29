// camera.h - perspective camera, view/projection matrices (row-major,
// HLSL mul(v, M) convention), orbit helper for lobby showcase.
#pragma once

#include <cmath>
#include <cstring>

namespace ne::render {

struct Mat4 {
    float m[4][4] = {};
    static Mat4 identity() { Mat4 r; for (int i = 0; i < 4; ++i) r.m[i][i] = 1.0f; return r; }
};

inline Mat4 mul(const Mat4& a, const Mat4& b) {
    Mat4 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a.m[i][k] * b.m[k][j];
            r.m[i][j] = s;
        }
    return r;
}

inline Mat4 translation(float x, float y, float z) {
    Mat4 r = Mat4::identity();
    r.m[3][0] = x; r.m[3][1] = y; r.m[3][2] = z;
    return r;
}
inline Mat4 scaling(float x, float y, float z) {
    Mat4 r = Mat4::identity();
    r.m[0][0] = x; r.m[1][1] = y; r.m[2][2] = z;
    return r;
}
inline Mat4 rotationY(float rad) {
    Mat4 r = Mat4::identity();
    float c = std::cos(rad), s = std::sin(rad);
    r.m[0][0] = c; r.m[0][2] = -s; r.m[2][0] = s; r.m[2][2] = c;
    return r;
}

// Mirrors cbuffer FrameCB (register b0) + ObjectCB (b1) in HLSL.
struct FrameConstants {
    Mat4 view;
    Mat4 proj;
    Mat4 viewProj;
    float cameraPos[4] = {0, 0, 0, 1};
    float time = 0, pad[3] = {0, 0, 0};
};
struct ObjectConstants {
    Mat4 world;
    Mat4 worldInvTranspose;
};

struct Camera {
    float pos[3] = {0, 1.7f, -5.0f};
    float yaw = 0.0f;    // radians, 0 = looking +Z
    float pitch = 0.0f;  // radians, + = up
    float fovY = 1.2217f; // 70 degrees
    float aspect = 16.0f / 9.0f;
    float nearZ = 0.1f, farZ = 1000.0f;

    void forward(float out[3]) const {
        out[0] = std::sin(yaw) * std::cos(pitch);
        out[1] = std::sin(pitch);
        out[2] = std::cos(yaw) * std::cos(pitch);
    }

    Mat4 viewMatrix() const {
        float f[3]; forward(f);
        float up[3] = {0, 1, 0};
        float r[3] = {up[1]*f[2] - up[2]*f[1], up[2]*f[0] - up[0]*f[2],
                      up[0]*f[1] - up[1]*f[0]};
        float rl = std::sqrt(r[0]*r[0] + r[1]*r[1] + r[2]*r[2]);
        if (rl > 1e-6f) { r[0] /= rl; r[1] /= rl; r[2] /= rl; }
        float u[3] = {f[1]*r[2] - f[2]*r[1], f[2]*r[0] - f[0]*r[2],
                      f[0]*r[1] - f[1]*r[0]};
        Mat4 v = Mat4::identity();
        v.m[0][0] = r[0]; v.m[1][0] = r[1]; v.m[2][0] = r[2];
        v.m[0][1] = u[0]; v.m[1][1] = u[1]; v.m[2][1] = u[2];
        v.m[0][2] = f[0]; v.m[1][2] = f[1]; v.m[2][2] = f[2];
        v.m[3][0] = -(r[0]*pos[0] + r[1]*pos[1] + r[2]*pos[2]);
        v.m[3][1] = -(u[0]*pos[0] + u[1]*pos[1] + u[2]*pos[2]);
        v.m[3][2] = -(f[0]*pos[0] + f[1]*pos[1] + f[2]*pos[2]);
        return v;
    }

    // D3D clip space: z in [0,1], left-handed.
    Mat4 projMatrix() const {
        float t = 1.0f / std::tan(fovY * 0.5f);
        Mat4 p;
        p.m[0][0] = t / aspect;
        p.m[1][1] = t;
        p.m[2][2] = farZ / (farZ - nearZ);
        p.m[2][3] = 1.0f;
        p.m[3][2] = -nearZ * farZ / (farZ - nearZ);
        return p;
    }

    FrameConstants frameConstants(float time) const {
        FrameConstants fc;
        fc.view = viewMatrix();
        fc.proj = projMatrix();
        fc.viewProj = mul(fc.view, fc.proj);
        fc.cameraPos[0] = pos[0]; fc.cameraPos[1] = pos[1]; fc.cameraPos[2] = pos[2];
        fc.time = time;
        return fc;
    }

    // Lobby showcase: orbit a target at distance/height, look at it.
    void orbit(const float target[3], float distance, float height,
               float angleRad) {
        pos[0] = target[0] + std::sin(angleRad) * distance;
        pos[1] = target[1] + height;
        pos[2] = target[2] + std::cos(angleRad) * distance;
        float d[3] = {target[0] - pos[0], target[1] - pos[1], target[2] - pos[2]};
        yaw = std::atan2(d[0], d[2]);
        float horiz = std::sqrt(d[0]*d[0] + d[2]*d[2]);
        pitch = std::atan2(d[1], horiz);
    }
};

} // namespace ne::render
