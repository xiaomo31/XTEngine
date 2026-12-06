#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3() noexcept = default;
    constexpr Vec3(float vx, float vy, float vz) noexcept : x(vx), y(vy), z(vz) {}

    constexpr Vec3 operator+(const Vec3& r) const noexcept { return {x + r.x, y + r.y, z + r.z}; }
    constexpr Vec3 operator-(const Vec3& r) const noexcept { return {x - r.x, y - r.y, z - r.z}; }
    constexpr Vec3 operator*(float s) const noexcept { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator*(const Vec3& r) const noexcept { return {x * r.x, y * r.y, z * r.z}; }
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    constexpr Quat() noexcept = default;
    constexpr Quat(float qx, float qy, float qz, float qw) noexcept
        : x(qx), y(qy), z(qz), w(qw) {}

    static Quat Identity() noexcept { return {0.0f, 0.0f, 0.0f, 1.0f}; }

    static Quat FromAxisAngle(const Vec3& axis, float radians) noexcept {
        const float len = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
        if (len < 1e-6f) return Identity();
        const float inv = 1.0f / len;
        const float half = radians * 0.5f;
        const float s = std::sin(half);
        return {axis.x * inv * s, axis.y * inv * s, axis.z * inv * s, std::cos(half)};
    }

    static Quat FromEulerXYZ(float rx, float ry, float rz) noexcept {
        const float cx = std::cos(rx * 0.5f), sx = std::sin(rx * 0.5f);
        const float cy = std::cos(ry * 0.5f), sy = std::sin(ry * 0.5f);
        const float cz = std::cos(rz * 0.5f), sz = std::sin(rz * 0.5f);
        return {
            sx * cy * cz + cx * sy * sz,
            cx * sy * cz - sx * cy * sz,
            cx * cy * sz + sx * sy * cz,
            cx * cy * cz - sx * sy * sz,
        };
    }

    static Quat Normalize(const Quat& q) noexcept {
        const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
        if (len < 1e-6f) return Identity();
        const float inv = 1.0f / len;
        return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
    }

    static Quat Slerp(const Quat& a, const Quat& b, float t) noexcept {
        float cosTheta = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
        Quat b2 = b;
        if (cosTheta < 0.0f) {
            cosTheta = -cosTheta;
            b2 = {-b.x, -b.y, -b.z, -b.w};
        }
        if (cosTheta > 0.9995f) {
            return Normalize({a.x + (b2.x - a.x) * t, a.y + (b2.y - a.y) * t,
                              a.z + (b2.z - a.z) * t, a.w + (b2.w - a.w) * t});
        }
        const float theta = std::acos(std::clamp(cosTheta, -1.0f, 1.0f));
        const float sinTheta = std::sin(theta);
        const float w0 = std::sin((1.0f - t) * theta) / sinTheta;
        const float w1 = std::sin(t * theta) / sinTheta;
        return Normalize({a.x * w0 + b2.x * w1, a.y * w0 + b2.y * w1,
                          a.z * w0 + b2.z * w1, a.w * w0 + b2.w * w1});
    }
};

// Column-major 4x4 matrix matching GLSL / FpsCamera convention
struct alignas(16) Mat4 {
    float m[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };

    static Mat4 Identity() noexcept { return Mat4{}; }

    static Mat4 FromTRS(const Vec3& t, const Quat& qRaw, const Vec3& s) noexcept {
        const Quat q = Quat::Normalize(qRaw);
        const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
        const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;

        Mat4 out{};
        out.m[0] = (1.0f - 2.0f * (yy + zz)) * s.x;
        out.m[1] = (2.0f * (xy + wz)) * s.x;
        out.m[2] = (2.0f * (xz - wy)) * s.x;
        out.m[3] = 0.0f;

        out.m[4] = (2.0f * (xy - wz)) * s.y;
        out.m[5] = (1.0f - 2.0f * (xx + zz)) * s.y;
        out.m[6] = (2.0f * (yz + wx)) * s.y;
        out.m[7] = 0.0f;

        out.m[8] = (2.0f * (xz + wy)) * s.z;
        out.m[9] = (2.0f * (yz - wx)) * s.z;
        out.m[10] = (1.0f - 2.0f * (xx + yy)) * s.z;
        out.m[11] = 0.0f;

        out.m[12] = t.x;
        out.m[13] = t.y;
        out.m[14] = t.z;
        out.m[15] = 1.0f;
        return out;
    }

    static Mat4 Multiply(const Mat4& a, const Mat4& b) noexcept {
        Mat4 out{};
        for (int col = 0; col < 4; ++col) {
            const float b0 = b.m[col * 4 + 0];
            const float b1 = b.m[col * 4 + 1];
            const float b2 = b.m[col * 4 + 2];
            const float b3 = b.m[col * 4 + 3];
            out.m[col * 4 + 0] = a.m[0] * b0 + a.m[4] * b1 + a.m[8] * b2 + a.m[12] * b3;
            out.m[col * 4 + 1] = a.m[1] * b0 + a.m[5] * b1 + a.m[9] * b2 + a.m[13] * b3;
            out.m[col * 4 + 2] = a.m[2] * b0 + a.m[6] * b1 + a.m[10] * b2 + a.m[14] * b3;
            out.m[col * 4 + 3] = a.m[3] * b0 + a.m[7] * b1 + a.m[11] * b2 + a.m[15] * b3;
        }
        return out;
    }

    Vec3 ExtractTranslation() const noexcept { return {m[12], m[13], m[14]}; }

    float ExtractMaxScale() const noexcept {
        const float sx = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        const float sy = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
        const float sz = std::sqrt(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
        return std::max({sx, sy, sz});
    }
};

inline float Lerp(float a, float b, float t) noexcept { return a + (b - a) * t; }

inline Vec3 Lerp(const Vec3& a, const Vec3& b, float t) noexcept {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

}  // namespace engine
