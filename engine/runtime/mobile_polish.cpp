#include "engine/runtime/mobile_polish.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <thread>

#include "engine/rhi/platform/android_window_host.h"

#if defined(__unix__) || defined(__linux__) || defined(__ANDROID__)
#include <unistd.h>
#endif

namespace engine::runtime {

// ==================== 1. PipelineCacheStore ====================

bool PipelineCacheStore::LoadFromVfs(rhi::Device& device, const Vfs& vfs,
                                     std::string_view vfsPath, PipelineCacheReport& outReport) {
    outReport = PipelineCacheReport{};
    outReport.vfsPath = std::string(vfsPath);
    if (vfsPath.empty()) {
        outReport.state = PipelineCacheState::Disabled;
        return false;
    }

    std::vector<uint8_t> rawBytes;
    if (!vfs.ReadBinary(vfsPath, rawBytes) || rawBytes.empty()) {
        outReport.state = PipelineCacheState::ColdMiss;
        outReport.diagnostic = "No cached pipeline binary found; cold build";
        return true;
    }

    std::span<const std::byte> blob(reinterpret_cast<const std::byte*>(rawBytes.data()),
                                    rawBytes.size());
    const rhi::Result r = device.SetPipelineCacheBlob(blob);
    if (r.ok()) {
        outReport.state = PipelineCacheState::WarmHit;
        outReport.loadedBytes = rawBytes.size();
        outReport.diagnostic = "Warm pipeline cache loaded";
        return true;
    }

    // ENG-C-15: 损坏、截断或驱动/GPU UUID 不匹配的缓存静默自愈，由设备使用空缓存安全重建
    outReport.state = PipelineCacheState::CorruptedSelfHealed;
    outReport.loadedBytes = 0u;
    outReport.diagnostic =
        !r.message.empty() ? r.message : std::string("Pipeline cache invalid; self-healed");
    return true;
}

bool PipelineCacheStore::SaveToVfs(const rhi::Device& device, const Vfs& vfs,
                                   std::string_view vfsPath, PipelineCacheReport& ioReport) {
    if (vfsPath.empty()) return false;
    std::vector<std::byte> blob;
    const rhi::Result r = device.GetPipelineCacheBlob(blob);
    if (!r.ok() || blob.empty()) return false;

    std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(blob.data()), blob.size());
    if (!vfs.WriteBinary(vfsPath, bytes)) return false;

    ioReport.vfsPath = std::string(vfsPath);
    ioReport.savedBytes = blob.size();
    ++ioReport.saveCount;
    return true;
}

// ==================== 2. FramePacer ====================

FramePacer::FramePacer(uint32_t targetRefreshHz) {
    historyMs_.reserve(kHistoryCap);
    SetTargetRefreshHz(targetRefreshHz);
}

void FramePacer::SetTargetRefreshHz(uint32_t hz) noexcept {
    if (hz == 0u) {
        targetHz_ = 0u;
    } else if (hz <= 65u) {
        targetHz_ = 60u;
    } else if (hz <= 98u) {
        targetHz_ = 90u;
    } else {
        targetHz_ = 120u;
    }
}

uint32_t FramePacer::CycleRefreshHz() noexcept {
    if (targetHz_ == 60u) {
        targetHz_ = 90u;
    } else if (targetHz_ == 90u) {
        targetHz_ = 120u;
    } else {
        targetHz_ = 60u;
    }
    return targetHz_;
}

float FramePacer::GetTargetFrameMs() const noexcept {
    if (targetHz_ == 0u) return 8.333f;
    return 1000.0f / static_cast<float>(targetHz_);
}

float FramePacer::GetRecommendedDrsBudgetMs() const noexcept {
    // 预留 ~24% GPU 散热与合成器余量，保障在复杂海况/粒子爆发时稳定达标刷新率
    return std::max(4.5f, GetTargetFrameMs() * 0.76f);
}

void FramePacer::RecordFrameDurationMs(float frameMs) {
    const float clamped = std::clamp(frameMs, 0.1f, 250.0f);
    if (historyMs_.size() < kHistoryCap) {
        historyMs_.push_back(clamped);
    } else {
        historyMs_[writeIdx_] = clamped;
    }
    writeIdx_ = (writeIdx_ + 1u) % kHistoryCap;
    ++totalFrames_;
}

void FramePacer::PaceEndOfFrame(std::chrono::steady_clock::time_point frameStart,
                                bool allowSleep) const {
    if (!allowSleep || targetHz_ == 0u) return;
    const auto targetDur =
        std::chrono::microseconds(static_cast<int64_t>(1000000.0 / static_cast<double>(targetHz_)));
    const auto deadline = frameStart + targetDur;
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) return;

    const auto remain = deadline - now;
    if (remain > std::chrono::milliseconds(2)) {
        std::this_thread::sleep_for(remain - std::chrono::milliseconds(1));
    }
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
}

FramePacerStats FramePacer::GetStats() const noexcept {
    FramePacerStats s{};
    s.targetRefreshHz = targetHz_;
    s.targetFrameMs = GetTargetFrameMs();
    s.recommendedDrsBudgetMs = GetRecommendedDrsBudgetMs();
    s.totalFrames = totalFrames_;
    if (historyMs_.empty()) {
        s.avgFrameMs = s.targetFrameMs;
        s.p99FrameMs = s.targetFrameMs;
        s.avgFps = (s.targetFrameMs > 0.0f) ? (1000.0f / s.targetFrameMs) : 60.0f;
        return s;
    }

    double sum = 0.0;
    for (float v : historyMs_) sum += v;
    s.avgFrameMs = static_cast<float>(sum / static_cast<double>(historyMs_.size()));
    s.avgFps = (s.avgFrameMs > 0.05f) ? (1000.0f / s.avgFrameMs) : 0.0f;

    std::vector<float> sorted = historyMs_;
    std::sort(sorted.begin(), sorted.end());
    const size_t p99Idx =
        std::min(sorted.size() - 1u, static_cast<size_t>(sorted.size() * 99u / 100u));
    s.p99FrameMs = sorted[p99Idx];
    return s;
}

// ==================== 3. PinchGestureRecognizer ====================

void PinchGestureRecognizer::Reset() noexcept {
    ptrA_ = -1;
    ptrB_ = -1;
    ax_ = ay_ = bx_ = by_ = 0.0f;
    lastSpan_ = 0.0f;
}

void PinchGestureRecognizer::OnPointerDown(int32_t pointerId, float x, float y) noexcept {
    if (ptrA_ < 0) {
        ptrA_ = pointerId;
        ax_ = x;
        ay_ = y;
    } else if (ptrB_ < 0 && pointerId != ptrA_) {
        ptrB_ = pointerId;
        bx_ = x;
        by_ = y;
        lastSpan_ = std::hypot(bx_ - ax_, by_ - ay_);
    }
}

float PinchGestureRecognizer::OnPointerMove(int32_t pointerId, float x, float y) noexcept {
    if (pointerId == ptrA_) {
        ax_ = x;
        ay_ = y;
    } else if (pointerId == ptrB_) {
        bx_ = x;
        by_ = y;
    } else {
        return 0.0f;
    }
    if (ptrA_ >= 0 && ptrB_ >= 0) {
        const float curSpan = std::hypot(bx_ - ax_, by_ - ay_);
        float delta = 0.0f;
        if (lastSpan_ > 4.0f && curSpan > 4.0f) {
            delta = (curSpan - lastSpan_) * 0.020f;
        }
        lastSpan_ = curSpan;
        return delta;
    }
    return 0.0f;
}

void PinchGestureRecognizer::OnPointerUp(int32_t pointerId) noexcept {
    if (pointerId == ptrB_) {
        ptrB_ = -1;
        lastSpan_ = 0.0f;
    } else if (pointerId == ptrA_) {
        if (ptrB_ >= 0) {
            ptrA_ = ptrB_;
            ax_ = bx_;
            ay_ = by_;
            ptrB_ = -1;
        } else {
            ptrA_ = -1;
        }
        lastSpan_ = 0.0f;
    }
}

float PinchGestureRecognizer::ApplyZoomDelta(float currentDist, float zoomDelta, float minDist,
                                             float maxDist) noexcept {
    // 正值（双指张开 / 滚轮向上）拉近镜头减小距离，负值拉远镜头增大距离
    return std::clamp(currentDist - zoomDelta * 0.65f, minDist, maxDist);
}

// ==================== 4. HudCollapseStateMachine ====================

void HudCollapseStateMachine::SetMode(HudVisibilityMode mode) noexcept {
    if (mode_ != mode) {
        mode_ = mode;
        ++toggleCount_;
    }
}

HudVisibilityMode HudCollapseStateMachine::Toggle() noexcept {
    SetMode(mode_ == HudVisibilityMode::Full ? HudVisibilityMode::ImmersiveClean
                                             : HudVisibilityMode::Full);
    return mode_;
}

void HudCollapseStateMachine::Update(float dtSeconds) noexcept {
    const float target = (mode_ == HudVisibilityMode::Full) ? 1.0f : 0.0f;
    const float alpha = 1.0f - std::exp(-std::max(0.0f, dtSeconds) * 14.0f);
    hudOpacity_ += (target - hudOpacity_) * alpha;
    if (std::fabs(hudOpacity_ - target) < 0.01f) {
        hudOpacity_ = target;
    }
}

// ==================== 5. Haptics & RSS Monitor ====================

bool TriggerHaptic(HapticPattern pattern) {
    uint32_t durationMs = 12u;
    uint8_t amplitude = 96u;
    switch (pattern) {
        case HapticPattern::LightTap:
            durationMs = 12u;
            amplitude = 96u;
            break;
        case HapticPattern::BeaconCollect:
            durationMs = 34u;
            amplitude = 210u;
            break;
        case HapticPattern::BoatBoard:
            durationMs = 22u;
            amplitude = 160u;
            break;
        case HapticPattern::HeavyImpact:
            durationMs = 48u;
            amplitude = 240u;
            break;
    }
    return rhi::platform::AndroidNativeBridge::Instance().TriggerHapticVibration(durationMs,
                                                                                 amplitude);
}

uint64_t GetTotalHapticCount() noexcept {
    return rhi::platform::AndroidNativeBridge::Instance().GetHapticTriggerCount();
}

uint32_t GetLastHapticDurationMs() noexcept {
    return rhi::platform::AndroidNativeBridge::Instance().GetLastHapticDurationMs();
}

uint64_t ReadProcessRssKb() noexcept {
#if defined(__unix__) || defined(__linux__) || defined(__ANDROID__)
    std::ifstream ifs("/proc/self/statm");
    if (!ifs.is_open()) return 0u;
    uint64_t totalPages = 0u, residentPages = 0u;
    if (!(ifs >> totalPages >> residentPages)) return 0u;
    const long pageSize = ::sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) return 0u;
    return (residentPages * static_cast<uint64_t>(pageSize)) / 1024u;
#else
    return 0u;
#endif
}

}  // namespace engine::runtime
