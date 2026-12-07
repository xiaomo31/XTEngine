#include "engine/renderer/scene/fps_camera.h"

#include <algorithm>
#include <cmath>

namespace renderer::scene {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kMaxPitchRad = 89.0f * kDegToRad;

Vec3 Normalize(const Vec3& v) noexcept {
    float lenSq = v.x * v.x + v.y * v.y + v.z * v.z;
    if (lenSq <= 1e-12f) return {0.0f, 0.0f, 0.0f};
    float inv = 1.0f / std::sqrt(lenSq);
    return {v.x * inv, v.y * inv, v.z * inv};
}

Vec3 Cross(const Vec3& a, const Vec3& b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

float Dot(const Vec3& a, const Vec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

void NormalizePlane(float p[4]) noexcept {
    float len = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    if (len > 1e-8f) {
        float inv = 1.0f / len;
        p[0] *= inv;
        p[1] *= inv;
        p[2] *= inv;
        p[3] *= inv;
    }
}

}  // namespace

Mat4 Mat4::Identity() noexcept { return Mat4{}; }

Mat4 Mat4::PerspectiveZeroToOne(float fovYRad, float aspect, float zNear,
                                float zFar) noexcept {
    Mat4 out{};
    for (float& v : out.m) v = 0.0f;

    const float safeAspect = std::max(aspect, 1e-4f);
    const float safeNear = std::max(zNear, 1e-4f);
    const float safeFar = std::max(zFar, safeNear + 1e-3f);
    const float tanHalf = std::tan(std::clamp(fovYRad, 0.05f, 3.0f) * 0.5f);

    out.m[0 * 4 + 0] = 1.0f / (safeAspect * tanHalf);
    out.m[1 * 4 + 1] = 1.0f / tanHalf;
    out.m[2 * 4 + 2] = safeFar / (safeNear - safeFar);
    out.m[2 * 4 + 3] = -1.0f;
    out.m[3 * 4 + 2] = -(safeFar * safeNear) / (safeFar - safeNear);
    return out;
}

Mat4 Mat4::LookAtRH(const Vec3& eye, const Vec3& target, const Vec3& up) noexcept {
    const Vec3 f = Normalize({target.x - eye.x, target.y - eye.y, target.z - eye.z});
    const Vec3 s = Normalize(Cross(f, up));
    const Vec3 u = Cross(s, f);

    Mat4 out = Identity();
    out.m[0 * 4 + 0] = s.x;
    out.m[1 * 4 + 0] = s.y;
    out.m[2 * 4 + 0] = s.z;
    out.m[3 * 4 + 0] = -Dot(s, eye);

    out.m[0 * 4 + 1] = u.x;
    out.m[1 * 4 + 1] = u.y;
    out.m[2 * 4 + 1] = u.z;
    out.m[3 * 4 + 1] = -Dot(u, eye);

    out.m[0 * 4 + 2] = -f.x;
    out.m[1 * 4 + 2] = -f.y;
    out.m[2 * 4 + 2] = -f.z;
    out.m[3 * 4 + 2] = Dot(f, eye);
    return out;
}

Mat4 Mat4::Multiply(const Mat4& a, const Mat4& b) noexcept {
    Mat4 out{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a.m[k * 4 + row] * b.m[col * 4 + k];
            }
            out.m[col * 4 + row] = sum;
        }
    }
    return out;
}

Mat4 Mat4::Invert(const Mat4& in) noexcept {
    double a[4][8]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = static_cast<double>(in.m[c * 4 + r]);
            a[r][4 + c] = (r == c) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        double maxAbs = std::abs(a[col][col]);
        for (int r = col + 1; r < 4; ++r) {
            double v = std::abs(a[r][col]);
            if (v > maxAbs) {
                maxAbs = v;
                pivot = r;
            }
        }
        if (maxAbs < 1e-12) return Identity();
        if (pivot != col) {
            for (int k = 0; k < 8; ++k) std::swap(a[col][k], a[pivot][k]);
        }
        double invDiag = 1.0 / a[col][col];
        for (int k = 0; k < 8; ++k) a[col][k] *= invDiag;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            double factor = a[r][col];
            for (int k = 0; k < 8; ++k) a[r][k] -= factor * a[col][k];
        }
    }
    Mat4 out{};
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            out.m[c * 4 + r] = static_cast<float>(a[r][4 + c]);
        }
    }
    return out;
}

void FpsCamera::SetAngles(float yawRad, float pitchRad) noexcept {
    yawRad_ = yawRad;
    pitchRad_ = std::clamp(pitchRad, -kMaxPitchRad, kMaxPitchRad);
}

float FpsCamera::GetYawDeg() const noexcept { return yawRad_ * kRadToDeg; }
float FpsCamera::GetPitchDeg() const noexcept { return pitchRad_ * kRadToDeg; }

void FpsCamera::SetProjection(float fovYDeg, float nearZ, float farZ) noexcept {
    fovYDeg_ = std::clamp(fovYDeg, 15.0f, 140.0f);
    nearZ_ = std::max(nearZ, 0.01f);
    farZ_ = std::max(farZ, nearZ_ + 1.0f);
}

void FpsCamera::SetSpeeds(float moveUnitsPerSec, float sprintMultiplier,
                          float radPerRawCount) noexcept {
    moveSpeed_ = std::max(0.0f, moveUnitsPerSec);
    sprintMult_ = std::max(1.0f, sprintMultiplier);
    mouseSensitivity_ = std::max(0.0f, radPerRawCount);
}

Vec3 FpsCamera::GetForwardDir() const noexcept {
    const float cp = std::cos(pitchRad_);
    return Normalize({
        std::sin(yawRad_) * cp,
        std::sin(pitchRad_),
        -std::cos(yawRad_) * cp,
    });
}

Vec3 FpsCamera::GetRightDir() const noexcept {
    return Normalize(Cross(GetForwardDir(), {0.0f, 1.0f, 0.0f}));
}

Vec3 FpsCamera::GetUpDir() const noexcept {
    return Normalize(Cross(GetRightDir(), GetForwardDir()));
}

void FpsCamera::Update(const CameraInputState& input, float dtSeconds) noexcept {
    yawRad_ += input.rawMouseDx * mouseSensitivity_;
    pitchRad_ = std::clamp(pitchRad_ - input.rawMouseDy * mouseSensitivity_,
                           -kMaxPitchRad, kMaxPitchRad);

    if (dtSeconds <= 0.0f) return;

    const Vec3 fwd = GetForwardDir();
    const Vec3 right = GetRightDir();
    const Vec3 worldUp{0.0f, 1.0f, 0.0f};

    Vec3 wish{
        fwd.x * input.moveForward + right.x * input.moveRight + worldUp.x * input.moveUp,
        fwd.y * input.moveForward + right.y * input.moveRight + worldUp.y * input.moveUp,
        fwd.z * input.moveForward + right.z * input.moveRight + worldUp.z * input.moveUp,
    };
    const float wishLenSq = wish.x * wish.x + wish.y * wish.y + wish.z * wish.z;
    if (wishLenSq > 1.0f) {
        wish = Normalize(wish);
    }

    const float speed = moveSpeed_ * (input.sprint ? sprintMult_ : 1.0f) * dtSeconds;
    pos_.x += wish.x * speed;
    pos_.y += wish.y * speed;
    pos_.z += wish.z * speed;
}

Mat4 FpsCamera::GetViewMatrix() const noexcept {
    const Vec3 fwd = GetForwardDir();
    const Vec3 target{pos_.x + fwd.x, pos_.y + fwd.y, pos_.z + fwd.z};
    return Mat4::LookAtRH(pos_, target, {0.0f, 1.0f, 0.0f});
}

Mat4 FpsCamera::GetProjMatrix(float aspect) const noexcept {
    return Mat4::PerspectiveZeroToOne(fovYDeg_ * kDegToRad, aspect, nearZ_, farZ_);
}

Mat4 FpsCamera::GetJitteredProjMatrix(float aspect, float jitterNdcX,
                                      float jitterNdcY) const noexcept {
    Mat4 p = GetProjMatrix(aspect);
    // 在列主序投影矩阵第 2 列（对应 z_view 乘项，经透视除法后偏移 NDC x/y）施加子像素抖动
    p.m[2 * 4 + 0] += jitterNdcX;
    p.m[2 * 4 + 1] += jitterNdcY;
    return p;
}

Mat4 FpsCamera::GetViewProjMatrix(float aspect) const noexcept {
    return Mat4::Multiply(GetProjMatrix(aspect), GetViewMatrix());
}

Mat4 FpsCamera::GetJitteredViewProjMatrix(float aspect, float jitterNdcX,
                                          float jitterNdcY) const noexcept {
    return Mat4::Multiply(GetJitteredProjMatrix(aspect, jitterNdcX, jitterNdcY), GetViewMatrix());
}

Mat4 FpsCamera::GetInvViewProjMatrix(float aspect) const noexcept {
    return Mat4::Invert(GetViewProjMatrix(aspect));
}

void FpsCamera::ComputeHaltonJitterNdc(uint64_t frameIndex, uint32_t width, uint32_t height,
                                       float& outJitterNdcX, float& outJitterNdcY) noexcept {
    // 8 样本周期 Halton(2, 3) 序列，值域 [-0.5, +0.5] 像素 -> 转换为 NDC [-1/W, +1/W]
    static constexpr float kHaltonX[8] = {
        0.5f - 0.5f,   0.25f - 0.5f,  0.75f - 0.5f,  0.125f - 0.5f,
        0.625f - 0.5f, 0.375f - 0.5f, 0.875f - 0.5f, 0.0625f - 0.5f,
    };
    static constexpr float kHaltonY[8] = {
        0.33333334f - 0.5f, 0.66666667f - 0.5f, 0.11111111f - 0.5f, 0.44444445f - 0.5f,
        0.77777779f - 0.5f, 0.22222222f - 0.5f, 0.55555556f - 0.5f, 0.88888889f - 0.5f,
    };
    const uint32_t idx = static_cast<uint32_t>(frameIndex & 7ull);
    const float w = static_cast<float>(std::max<uint32_t>(1u, width));
    const float h = static_cast<float>(std::max<uint32_t>(1u, height));
    outJitterNdcX = (kHaltonX[idx] * 2.0f) / w;
    outJitterNdcY = (kHaltonY[idx] * 2.0f) / h;
}

gpu_driven::FrustumPlanes FpsCamera::ExtractFrustumPlanes(float aspect) const noexcept {
    const Mat4 vp = GetViewProjMatrix(aspect);
    auto row = [&](int r, int c) -> float { return vp.m[c * 4 + r]; };

    gpu_driven::FrustumPlanes fp{};
    for (int c = 0; c < 4; ++c) {
        fp.planes[0][c] = row(3, c) + row(0, c);  // Left:   x_clip >= -w_clip
        fp.planes[1][c] = row(3, c) - row(0, c);  // Right:  x_clip <=  w_clip
        fp.planes[2][c] = row(3, c) + row(1, c);  // Bottom: y_clip >= -w_clip
        fp.planes[3][c] = row(3, c) - row(1, c);  // Top:    y_clip <=  w_clip
        fp.planes[4][c] = row(2, c);              // Near:   z_clip >=  0 ([0,1] Z 约定)
        fp.planes[5][c] = row(3, c) - row(2, c);  // Far:    z_clip <=  w_clip
    }
    for (int i = 0; i < 6; ++i) {
        NormalizePlane(fp.planes[i]);
    }
    return fp;
}

}  // namespace renderer::scene
