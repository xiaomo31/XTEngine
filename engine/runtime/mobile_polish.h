#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine/core/vfs.h"
#include "engine/rhi/core/rhi.h"

namespace engine::runtime {

// ==================== 1. Vulkan PipelineCache 持久化与损坏自愈 (ENG-C-15) ====================

enum class PipelineCacheState : uint8_t {
    Disabled = 0,
    ColdMiss = 1,
    WarmHit = 2,
    CorruptedSelfHealed = 3,
};

struct PipelineCacheReport {
    PipelineCacheState state = PipelineCacheState::Disabled;
    std::string vfsPath;
    size_t loadedBytes = 0u;
    size_t savedBytes = 0u;
    uint32_t saveCount = 0u;
    double initDurationMs = 0.0;
    std::string diagnostic;

    const char* StateLabel() const noexcept {
        switch (state) {
            case PipelineCacheState::Disabled: return "OFF";
            case PipelineCacheState::ColdMiss: return "COLD";
            case PipelineCacheState::WarmHit: return "HIT";
            case PipelineCacheState::CorruptedSelfHealed: return "HEALED";
        }
        return "OFF";
    }
};

class PipelineCacheStore {
public:
    // 在任何管线创建前从 VFS 载入缓存；若文件缺失/截断/校验失败/驱动不匹配，静默自愈不崩溃
    static bool LoadFromVfs(rhi::Device& device, const Vfs& vfs, std::string_view vfsPath,
                            PipelineCacheReport& outReport);

    // 导出当前设备管线缓存并写回 VFS 持久化文件
    static bool SaveToVfs(const rhi::Device& device, const Vfs& vfs, std::string_view vfsPath,
                          PipelineCacheReport& ioReport);
};

// ==================== 2. 60Hz / 90Hz / 120Hz 帧步调与 DRS 预算联动 ====================

struct FramePacerStats {
    uint32_t targetRefreshHz = 60u;
    float targetFrameMs = 16.667f;
    float recommendedDrsBudgetMs = 12.6f;
    float avgFrameMs = 16.667f;
    float p99FrameMs = 16.667f;
    float avgFps = 60.0f;
    uint64_t totalFrames = 0u;
};

class FramePacer {
public:
    explicit FramePacer(uint32_t targetRefreshHz = 60u);

    void SetTargetRefreshHz(uint32_t hz) noexcept;
    uint32_t GetTargetRefreshHz() const noexcept { return targetHz_; }
    uint32_t CycleRefreshHz() noexcept;  // 60 -> 90 -> 120 -> 60

    float GetTargetFrameMs() const noexcept;
    float GetRecommendedDrsBudgetMs() const noexcept;

    void RecordFrameDurationMs(float frameMs);
    void PaceEndOfFrame(std::chrono::steady_clock::time_point frameStart,
                        bool allowSleep = true) const;

    FramePacerStats GetStats() const noexcept;

private:
    static constexpr size_t kHistoryCap = 120u;
    uint32_t targetHz_ = 60u;
    std::vector<float> historyMs_;
    size_t writeIdx_ = 0u;
    uint64_t totalFrames_ = 0u;
};

// ==================== 3. 双指捏合缩放手势识别器 ====================

class PinchGestureRecognizer {
public:
    void Reset() noexcept;
    void OnPointerDown(int32_t pointerId, float x, float y) noexcept;
    // 返回本步缩放增量（正值=双指张开放大/拉近镜头，负值=双指捏合缩小/拉远镜头）
    float OnPointerMove(int32_t pointerId, float x, float y) noexcept;
    void OnPointerUp(int32_t pointerId) noexcept;

    bool IsPinching() const noexcept { return ptrA_ >= 0 && ptrB_ >= 0; }
    float GetCurrentSpan() const noexcept { return lastSpan_; }

    static float ApplyZoomDelta(float currentDist, float zoomDelta, float minDist = 2.6f,
                                float maxDist = 12.0f) noexcept;

private:
    int32_t ptrA_ = -1;
    int32_t ptrB_ = -1;
    float ax_ = 0.0f, ay_ = 0.0f;
    float bx_ = 0.0f, by_ = 0.0f;
    float lastSpan_ = 0.0f;
};

// ==================== 4. 一键沉浸观景 HUD 折叠状态机 ====================

enum class HudVisibilityMode : uint8_t {
    Full = 0,
    ImmersiveClean = 1,
};

class HudCollapseStateMachine {
public:
    void SetMode(HudVisibilityMode mode) noexcept;
    HudVisibilityMode Toggle() noexcept;
    void Update(float dtSeconds) noexcept;

    HudVisibilityMode GetMode() const noexcept { return mode_; }
    bool IsImmersive() const noexcept { return mode_ == HudVisibilityMode::ImmersiveClean; }
    float GetHudOpacity() const noexcept { return hudOpacity_; }
    uint32_t GetToggleCount() const noexcept { return toggleCount_; }

private:
    HudVisibilityMode mode_ = HudVisibilityMode::Full;
    float hudOpacity_ = 1.0f;
    uint32_t toggleCount_ = 0u;
};

// ==================== 5. 移动端触觉微震与进程内存监控 ====================

enum class HapticPattern : uint8_t {
    LightTap = 0,
    BeaconCollect = 1,
    BoatBoard = 2,
    HeavyImpact = 3,
};

bool TriggerHaptic(HapticPattern pattern);
uint64_t GetTotalHapticCount() noexcept;
uint32_t GetLastHapticDurationMs() noexcept;

// 读取当前进程常驻物理内存 RSS（KB，Linux/Android /proc/self/statm）
uint64_t ReadProcessRssKb() noexcept;

}  // namespace engine::runtime
