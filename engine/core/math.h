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
    constexpr Vec3 operator-() const noexcept { return {-x, -y, -z}; }
    constexpr Vec3 operator*(float s) const noexcept { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator/(float s) const noexcept {
        const float inv = (s != 0.0f) ? (1.0f / s) : 0.0f;
        return {x * inv, y * inv, z * inv};
    }
    constexpr Vec3 operator*(const Vec3& r) const noexcept { return {x * r.x, y * r.y, z * r.z}; }
    constexpr Vec3& operator+=(const Vec3& r) noexcept {
        x += r.x;
        y += r.y;
        z += r.z;
        return *this;
    }
    constexpr Vec3& operator-=(const Vec3& r) noexcept {
        x -= r.x;
        y -= r.y;
        z -= r.z;
        return *this;
    }
    constexpr Vec3& operator*=(float s) noexcept {
        x *= s;
        y *= s;
        z *= s;
        return *this;
    }
};

constexpr Vec3 operator*(float s, const Vec3& v) noexcept { return {v.x * s, v.y * s, v.z * s}; }

constexpr float Dot(const Vec3& a, const Vec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

constexpr Vec3 Cross(const Vec3& a, const Vec3& b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

constexpr float LengthSq(const Vec3& v) noexcept { return Dot(v, v); }

inline float Length(const Vec3& v) noexcept { return std::sqrt(LengthSq(v)); }

inline Vec3 Normalize(const Vec3& v, const Vec3& fallback = {0.0f, 1.0f, 0.0f}) noexcept {
    const float lenSq = LengthSq(v);
    if (lenSq < 1e-12f) return fallback;
    const float inv = 1.0f / std::sqrt(lenSq);
    return {v.x * inv, v.y * inv, v.z * inv};
}

inline Vec3 MinVec(const Vec3& a, const Vec3& b) noexcept {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

inline Vec3 MaxVec(const Vec3& a, const Vec3& b) noexcept {
    return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

inline Vec3 AbsVec(const Vec3& v) noexcept {
    return {std::fabs(v.x), std::fabs(v.y), std::fabs(v.z)};
}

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

    static constexpr Quat Multiply(const Quat& a, const Quat& b) noexcept {
        return {
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
        };
    }

    static constexpr Quat Conjugate(const Quat& q) noexcept { return {-q.x, -q.y, -q.z, q.w}; }

    static constexpr Vec3 RotateVec(const Quat& q, const Vec3& v) noexcept {
        const Vec3 u{q.x, q.y, q.z};
        const Vec3 t = 2.0f * Cross(u, v);
        return v + q.w * t + Cross(u, t);
    }

    static Quat IntegrateAngular(const Quat& q, const Vec3& omega, float dt) noexcept {
        const Quat dq = Multiply({omega.x, omega.y, omega.z, 0.0f}, q);
        const float halfDt = 0.5f * dt;
        return Normalize({q.x + dq.x * halfDt, q.y + dq.y * halfDt,
                          q.z + dq.z * halfDt, q.w + dq.w * halfDt});
    }
};

// Column-major 3x3 matrix for rigid-body orientation & world inverse inertia tensors
struct Mat3 {
    float c[3][3] = {
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f},
    };

    static constexpr Mat3 Identity() noexcept { return Mat3{}; }
    static constexpr Mat3 Zero() noexcept {
        Mat3 m{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) m.c[i][j] = 0.0f;
        return m;
    }

    static Mat3 FromQuat(const Quat& qRaw) noexcept {
        const Quat q = Quat::Normalize(qRaw);
        const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
        const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
        Mat3 r{};
        r.c[0][0] = 1.0f - 2.0f * (yy + zz);
        r.c[0][1] = 2.0f * (xy + wz);
        r.c[0][2] = 2.0f * (xz - wy);

        r.c[1][0] = 2.0f * (xy - wz);
        r.c[1][1] = 1.0f - 2.0f * (xx + zz);
        r.c[1][2] = 2.0f * (yz + wx);

        r.c[2][0] = 2.0f * (xz + wy);
        r.c[2][1] = 2.0f * (yz - wx);
        r.c[2][2] = 1.0f - 2.0f * (xx + yy);
        return r;
    }

    Vec3 Column(int col) const noexcept { return {c[col][0], c[col][1], c[col][2]}; }

    Vec3 MultiplyVec(const Vec3& v) const noexcept {
        return {
            c[0][0] * v.x + c[1][0] * v.y + c[2][0] * v.z,
            c[0][1] * v.x + c[1][1] * v.y + c[2][1] * v.z,
            c[0][2] * v.x + c[1][2] * v.y + c[2][2] * v.z,
        };
    }

    // Computes R * diag(d) * R^T (world-space inverse inertia tensor from diagonal local tensor)
    static Mat3 RotateDiagonal(const Mat3& r, const Vec3& d) noexcept {
        Mat3 out{};
        for (int col = 0; col < 3; ++col) {
            for (int row = 0; row < 3; ++row) {
                out.c[col][row] = r.c[0][row] * d.x * r.c[0][col] +
                                  r.c[1][row] * d.y * r.c[1][col] +
                                  r.c[2][row] * d.z * r.c[2][col];
            }
        }
        return out;
    }
};

struct Aabb {
    Vec3 min{0.0f, 0.0f, 0.0f};
    Vec3 max{0.0f, 0.0f, 0.0f};

    constexpr Vec3 Center() const noexcept { return (min + max) * 0.5f; }
    constexpr Vec3 HalfExtents() const noexcept { return (max - min) * 0.5f; }

    constexpr float SurfaceArea() const noexcept {
        const Vec3 d = max - min;
        return 2.0f * (d.x * d.y + d.y * d.z + d.z * d.x);
    }

    constexpr bool Overlaps(const Aabb& o) const noexcept {
        return (min.x <= o.max.x && max.x >= o.min.x) &&
               (min.y <= o.max.y && max.y >= o.min.y) &&
               (min.z <= o.max.z && max.z >= o.min.z);
    }

    constexpr bool Contains(const Aabb& o) const noexcept {
        return (min.x <= o.min.x && max.x >= o.max.x) &&
               (min.y <= o.min.y && max.y >= o.max.y) &&
               (min.z <= o.min.z && max.z >= o.max.z);
    }

    static Aabb Union(const Aabb& a, const Aabb& b) noexcept {
        return {MinVec(a.min, b.min), MaxVec(a.max, b.max)};
    }

    Aabb Expanded(float margin) const noexcept {
        const Vec3 m{margin, margin, margin};
        return {min - m, max + m};
    }

    bool IntersectRay(const Vec3& origin, const Vec3& invDir, float maxDist,
                      float& outTMin) const noexcept {
        float t0 = 0.0f;
        float t1 = maxDist;
        const float o[3] = {origin.x, origin.y, origin.z};
        const float id[3] = {invDir.x, invDir.y, invDir.z};
        const float bmin[3] = {min.x, min.y, min.z};
        const float bmax[3] = {max.x, max.y, max.z};
        for (int i = 0; i < 3; ++i) {
            float ta = (bmin[i] - o[i]) * id[i];
            float tb = (bmax[i] - o[i]) * id[i];
            if (ta > tb) std::swap(ta, tb);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tb);
            if (t1 < t0) return false;
        }
        outTMin = t0;
        return true;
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
