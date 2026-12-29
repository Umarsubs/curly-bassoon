// math.h - vectors, matrices, quaternions. Right-handed, Z-up
// (CoD/Battlefield convention), degrees at API edges.
#pragma once
#include <cmath>
#include <algorithm>

namespace ne {

constexpr float kPi = 3.14159265358979323846f;
inline float DegToRad(float d) { return d * kPi / 180.0f; }
inline float RadToDeg(float r) { return r * 180.0f / kPi; }
inline float Clamp(float v, float lo, float hi) { return std::clamp(v, lo, hi); }
inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float Smoothstep(float e0, float e1, float x) {
    float t = Clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

struct Vec2 { float x = 0, y = 0;
    Vec2 operator+(Vec2 o) const { return {x + o.x, y + o.y}; }
    Vec2 operator-(Vec2 o) const { return {x - o.x, y - o.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; } };

struct Vec3 { float x = 0, y = 0, z = 0;
    Vec3 operator+(Vec3 o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(Vec3 o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3 operator+() const { return *this; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    float Dot(Vec3 o) const { return x * o.x + y * o.y + z * o.z; }
    Vec3 Cross(Vec3 o) const { return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x}; }
    float Length() const { return std::sqrt(Dot(*this)); }
    Vec3 Normalized() const { float l = Length(); return l > 0 ? *this / l : Vec3{}; } };

struct Vec4 { float x = 0, y = 0, z = 0, w = 0; };

struct Quat { float x = 0, y = 0, z = 0, w = 1;
    static Quat AxisAngle(Vec3 axis, float degrees) {
        float half = DegToRad(degrees) * 0.5f, s = std::sin(half);
        Vec3 a = axis.Normalized();
        return {a.x * s, a.y * s, a.z * s, std::cos(half)};
    }
    Quat operator*(const Quat& o) const {
        return {w * o.x + x * o.w + y * o.z - z * o.y,
                w * o.y - x * o.z + y * o.w + z * o.x,
                w * o.z + x * o.y - y * o.x + z * o.w,
                w * o.w - x * o.x - y * o.y - z * o.z};
    }
    Vec3 Rotate(Vec3 v) const {
        Vec3 q{x, y, z};
        return v + q.Cross(q.Cross(v) + v * w) * 2.0f;
    } };

struct Mat4 { float m[4][4] = {};
    static Mat4 Identity() { Mat4 r; for (int i = 0; i < 4; ++i) r.m[i][i] = 1; return r; }
    static Mat4 Translation(Vec3 t) { Mat4 r = Identity(); r.m[3][0] = t.x; r.m[3][1] = t.y; r.m[3][2] = t.z; return r; }
    static Mat4 Scale(Vec3 s) { Mat4 r = Identity(); r.m[0][0] = s.x; r.m[1][1] = s.y; r.m[2][2] = s.z; return r; }
    static Mat4 Perspective(float fovYDeg, float aspect, float zNear, float zFar) {
        Mat4 r; float f = 1.0f / std::tan(DegToRad(fovYDeg) * 0.5f);
        r.m[0][0] = f / aspect; r.m[1][1] = f;
        r.m[2][2] = zFar / (zFar - zNear); r.m[2][3] = 1.0f;
        r.m[3][2] = -zNear * zFar / (zFar - zNear);
        return r;
    }
    Mat4 operator*(const Mat4& o) const {
        Mat4 r;
        for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) {
            float s = 0; for (int k = 0; k < 4; ++k) s += m[i][k] * o.m[k][j];
            r.m[i][j] = s;
        }
        return r;
    } };

struct Transform { Vec3 position; Quat rotation; Vec3 scale{1, 1, 1}; };
struct Color { float r = 1, g = 1, b = 1, a = 1; };
struct Bounds { Vec3 mins, maxs;
    Vec3 Center() const { return (mins + maxs) * 0.5f; }
    float Radius() const { return (maxs - mins).Length() * 0.5f; } };

} // namespace ne
