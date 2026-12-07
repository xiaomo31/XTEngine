#pragma once

#include "engine/renderer/passes/gpu_driven_culler.h"

namespace renderer::scene {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct alignas(16) Mat4 {
    // 列主序 4x4 矩阵（直接对齐 GLSL std140 / SPIR-V mat4 内存布局：m[col * 4 + row]）
    float m[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };

    static Mat4 Identity() noexcept;
    static Mat4 PerspectiveZeroToOne(float fovYRad, float aspect, float zNear,
                                     float zFar) noexcept;
    static Mat4 LookAtRH(const Vec3& eye, const Vec3& target, const Vec3& up) noexcept;
    static Mat4 Multiply(const Mat4& a, const Mat4& b) noexcept;
    static Mat4 Invert(const Mat4& m) noexcept;
};

// 平台无关的相机输入增量（由上层平台桥接器从 InputController / GamepadSubsystem 采样填充）
struct CameraInputState {
    float moveForward = 0.0f;  // [-1, +1] W/S 或左摇杆 Y
    float moveRight = 0.0f;    // [-1, +1] D/A 或左摇杆 X
    float moveUp = 0.0f;       // [-1, +1] E/Q 或肩键升降
    float rawMouseDx = 0.0f;   // 原始鼠标 X 增量（绕过系统加速 C-05）
    float rawMouseDy = 0.0f;   // 原始鼠标 Y 增量
    bool sprint = false;       // Shift 加速漫游
};

class FpsCamera {
public:
    FpsCamera() = default;

    void SetPosition(float x, float y, float z) noexcept { pos_ = {x, y, z}; }
    Vec3 GetPosition() const noexcept { return pos_; }

    void SetAngles(float yawRad, float pitchRad) noexcept;
    float GetYawRad() const noexcept { return yawRad_; }
    float GetPitchRad() const noexcept { return pitchRad_; }
    float GetYawDeg() const noexcept;
    float GetPitchDeg() const noexcept;

    void SetProjection(float fovYDeg, float nearZ, float farZ) noexcept;
    float GetNearZ() const noexcept { return nearZ_; }
    float GetFarZ() const noexcept { return farZ_; }
    void SetSpeeds(float moveUnitsPerSec, float sprintMultiplier,
                   float radPerRawCount) noexcept;

    Vec3 GetForwardDir() const noexcept;
    Vec3 GetRightDir() const noexcept;
    Vec3 GetUpDir() const noexcept;

    void Update(const CameraInputState& input, float dtSeconds) noexcept;

    Mat4 GetViewMatrix() const noexcept;
    Mat4 GetProjMatrix(float aspect) const noexcept;
    Mat4 GetJitteredProjMatrix(float aspect, float jitterNdcX, float jitterNdcY) const noexcept;
    Mat4 GetViewProjMatrix(float aspect) const noexcept;
    Mat4 GetJitteredViewProjMatrix(float aspect, float jitterNdcX,
                                   float jitterNdcY) const noexcept;
    Mat4 GetInvViewProjMatrix(float aspect) const noexcept;

    // 计算 TAA Halton(2, 3) 子像素抖动（返回 NDC 偏移 [-1/w, +1/w]）
    static void ComputeHaltonJitterNdc(uint64_t frameIndex, uint32_t width, uint32_t height,
                                       float& outJitterNdcX, float& outJitterNdcY) noexcept;

    // 从当前 ViewProj 矩阵提取世界空间归一化 6 视锥平面（供 GPU Compute 剔除与 CPU 回退共用）
    gpu_driven::FrustumPlanes ExtractFrustumPlanes(float aspect) const noexcept;

private:
    Vec3 pos_{0.0f, 2.2f, 9.0f};
    float yawRad_ = 0.0f;
    float pitchRad_ = -0.18f;

    float fovYDeg_ = 60.0f;
    float nearZ_ = 0.1f;
    float farZ_ = 120.0f;

    float moveSpeed_ = 6.0f;
    float sprintMult_ = 2.5f;
    float mouseSensitivity_ = 0.0025f;
};

}  // namespace renderer::scene
