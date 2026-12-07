#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/rhi/core/rhi.h"

namespace renderer::graph {

struct GpuPassTiming {
    std::string name;
    rhi::QueueType queue = rhi::QueueType::Graphics;
    double durationMs = 0.0;
    double smoothedMs = 0.0;
    double startOffsetMs = 0.0;  // 相对本帧最早 GPU 时间戳的偏移（供 Chrome Tracing 时间轴使用）
    bool valid = false;
};

struct GpuProfilerSnapshot {
    uint64_t frameIndex = 0;
    bool supported = false;
    bool valid = false;
    double totalGpuMs = 0.0;     // 所有有效 Pass GPU 耗时之和
    double spanGpuMs = 0.0;      // 帧内最早开始到最晚结束的 GPU 跨度（反映跨队列重叠）
    double smoothedTotalGpuMs = 0.0;
    std::vector<GpuPassTiming> passes;
};

// 基于 RHI QueryPool(Timestamp) 的帧环零阻塞 GPU Pass 级性能剖析器：
//   - 每帧槽独占一个 QueryPool（默认 3 槽），仅在关联的所有 SubmissionToken 完成后以 timeoutNs=0
//     无阻塞收割，严禁帧内 WaitIdle（严格满足 RHI-Q-10 / RA-Q-10）。
//   - 与 RenderGraph::ExecuteParallel 深度联动，支持多队列（Graphics + Async Compute）与多线程
//     无锁并行录制（每 Pass 拥有独立 [2*i, 2*i+1] 查询槽并在自身命令列表内 Reset+Write）。
//   - 内置 64 帧 CPU/GPU 耗时环形历史与标准 Chrome Tracing (chrome://tracing / Perfetto) JSON 导出。
class GpuProfiler {
public:
    static constexpr uint32_t kMaxSlots = 3;
    static constexpr uint32_t kMaxPassesPerFrame = 64;
    static constexpr uint32_t kHistoryLength = 64;

    GpuProfiler() = default;
    ~GpuProfiler();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device,
                                         uint32_t maxPasses = kMaxPassesPerFrame);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool IsEnabled() const noexcept { return enabled_ && supported_; }
    void SetEnabled(bool enabled) noexcept { enabled_ = enabled; }

    // 帧初调用：尝试无阻塞收割当前槽位的历史结果，并在槽位空闲时激活本帧录制
    void BeginFrame(uint64_t frameIndex, double cpuFrameMs = 0.0);

    // 主线程在派生并行录制线程前登记本帧所有存活 Pass 的名称与解析队列（录制期只读无锁）
    void PreparePasses(std::span<const std::string> passNames,
                       std::span<const rhi::QueueType> passQueues);

    // 供 RenderGraph 工作线程只读查询本 Pass 应使用的 QueryPool 与起止查询槽索引
    bool GetPassQueryRange(uint32_t livePassIdx, rhi::Handle<rhi::QueryPool>& outPool,
                           uint32_t& outBeginIdx, uint32_t& outEndIdx) const noexcept;

    // 帧末提交完毕后绑定本帧所有已提交队列的 SubmissionToken 水位
    void EndFrame(std::span<const rhi::SubmissionToken> submittedTokens);

    const GpuProfilerSnapshot& GetLastSnapshot() const noexcept { return lastSnapshot_; }

    // 获取最近 N 帧的 CPU/GPU 帧耗时历史（按时间从旧到新排列，用于 HUD 折线/柱状图）
    std::vector<float> GetCpuHistoryMs() const;
    std::vector<float> GetGpuHistoryMs() const;

    // 导出标准 Chrome Tracing / Perfetto JSON（包含最近若干完整帧的逐 Pass GPU 时间片事件）
    std::string ExportChromeTraceJson() const;

private:
    struct PassRecord {
        std::string name;
        rhi::QueueType queue = rhi::QueueType::Graphics;
        bool queryWritten = false;
    };

    struct FrameSlot {
        rhi::Handle<rhi::QueryPool> queryPool{};
        uint64_t frameIndex = 0;
        bool inFlight = false;
        std::vector<PassRecord> passes;
        std::vector<rhi::SubmissionToken> tokens;
    };

    struct TraceFrameRecord {
        uint64_t frameIndex = 0;
        double frameStartUs = 0.0;
        double cpuFrameMs = 0.0;
        std::vector<GpuPassTiming> passes;
    };

    void HarvestSlot(FrameSlot& slot);

    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool enabled_ = true;
    uint32_t maxPasses_ = kMaxPassesPerFrame;
    uint64_t timestampFrequencyHz_ = 0;

    std::array<FrameSlot, kMaxSlots> slots_{};
    FrameSlot* activeSlot_ = nullptr;
    uint64_t activeFrameIndex_ = 0;
    double activeCpuFrameMs_ = 0.0;

    GpuProfilerSnapshot lastSnapshot_{};
    std::unordered_map<std::string, double> passEmaMs_;

    std::array<float, kHistoryLength> cpuHistoryMs_{};
    std::array<float, kHistoryLength> gpuHistoryMs_{};
    uint32_t historyCount_ = 0;
    uint32_t historyHead_ = 0;

    static constexpr uint32_t kMaxTraceFrames = 16;
    std::vector<TraceFrameRecord> traceFrames_;
    double cumulativeTraceCursorUs_ = 0.0;
};

}  // namespace renderer::graph
