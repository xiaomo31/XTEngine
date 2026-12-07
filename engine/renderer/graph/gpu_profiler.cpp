#include "engine/renderer/graph/gpu_profiler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <sstream>

namespace renderer::graph {
namespace {

std::string EscapeJsonString(const std::string& src) {
    std::string out;
    out.reserve(src.size() + 4);
    for (char c : src) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

const char* QueueTrackName(rhi::QueueType q) noexcept {
    switch (q) {
        case rhi::QueueType::Graphics: return "GPU Graphics";
        case rhi::QueueType::Compute: return "GPU AsyncCompute";
        case rhi::QueueType::Copy: return "GPU Copy";
    }
    return "GPU Graphics";
}

uint32_t QueueTrackTid(rhi::QueueType q) noexcept {
    switch (q) {
        case rhi::QueueType::Graphics: return 1;
        case rhi::QueueType::Compute: return 2;
        case rhi::QueueType::Copy: return 3;
    }
    return 1;
}

}  // namespace

GpuProfiler::~GpuProfiler() { Shutdown(); }

rhi::Result GpuProfiler::Initialize(rhi::Device& device, uint32_t maxPasses) {
    Shutdown();
    device_ = &device;
    maxPasses_ = std::max<uint32_t>(1u, std::min<uint32_t>(maxPasses, kMaxPassesPerFrame));

    const rhi::Caps& caps = device.GetCaps();
    if (!caps.timestampQuery || caps.timestampFrequencyHz == 0 || caps.maxQueriesPerPool < 2) {
        supported_ = false;
        lastSnapshot_ = {};
        lastSnapshot_.supported = false;
        return rhi::Result::Success();
    }

    const uint32_t maxAllowedPasses = caps.maxQueriesPerPool / 2u;
    maxPasses_ = std::min(maxPasses_, maxAllowedPasses);
    timestampFrequencyHz_ = caps.timestampFrequencyHz;

    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        rhi::QueryPoolDesc qpd{};
        qpd.type = rhi::QueryType::Timestamp;
        qpd.count = maxPasses_ * 2u;
        qpd.debugName = "RenderGraphGpuProfilerPool";
        rhi::Result r = device.CreateQueryPool(qpd, slots_[i].queryPool);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        slots_[i].inFlight = false;
        slots_[i].passes.clear();
        slots_[i].tokens.clear();
    }

    supported_ = true;
    lastSnapshot_ = {};
    lastSnapshot_.supported = true;
    return rhi::Result::Success();
}

void GpuProfiler::Shutdown() {
    if (device_) {
        for (auto& slot : slots_) {
            if (slot.queryPool.IsValid()) {
                (void)device_->Destroy(slot.queryPool);
                slot.queryPool = {};
            }
            slot.inFlight = false;
            slot.passes.clear();
            slot.tokens.clear();
        }
    }
    device_ = nullptr;
    activeSlot_ = nullptr;
    supported_ = false;
    timestampFrequencyHz_ = 0;
    passEmaMs_.clear();
    traceFrames_.clear();
    historyCount_ = 0;
    historyHead_ = 0;
    cumulativeTraceCursorUs_ = 0.0;
    lastSnapshot_ = {};
}

void GpuProfiler::HarvestSlot(FrameSlot& slot) {
    if (!device_ || !slot.inFlight || !slot.queryPool.IsValid()) return;

    // 严格非阻塞检查：必须等待本帧所有涉及队列的 SubmissionToken 全部完成（零 WaitIdle）
    for (const auto& tok : slot.tokens) {
        if (tok.IsValid() && !device_->IsTokenComplete(tok)) {
            return;
        }
    }

    const uint32_t passCount = static_cast<uint32_t>(slot.passes.size());
    const uint32_t queryCount = passCount * 2u;

    GpuProfilerSnapshot snap{};
    snap.frameIndex = slot.frameIndex;
    snap.supported = supported_;

    if (queryCount > 0) {
        std::vector<rhi::QueryResult> raw(queryCount);
        rhi::Result qr = device_->GetQueryResults(slot.queryPool, 0, raw, 0);
        if (qr.ok()) {
            const double ticksToMs = 1000.0 / static_cast<double>(timestampFrequencyHz_);
            uint64_t minTick = std::numeric_limits<uint64_t>::max();
            uint64_t maxTick = 0;
            bool anyValid = false;

            for (uint32_t i = 0; i < passCount; ++i) {
                if (!slot.passes[i].queryWritten) continue;
                const auto& rBeg = raw[i * 2u];
                const auto& rEnd = raw[i * 2u + 1u];
                if (rBeg.available && rEnd.available && rEnd.value >= rBeg.value) {
                    minTick = std::min(minTick, rBeg.value);
                    maxTick = std::max(maxTick, rEnd.value);
                    anyValid = true;
                }
            }

            snap.passes.reserve(passCount);
            double totalMs = 0.0;
            for (uint32_t i = 0; i < passCount; ++i) {
                GpuPassTiming pt{};
                pt.name = slot.passes[i].name;
                pt.queue = slot.passes[i].queue;
                if (slot.passes[i].queryWritten) {
                    const auto& rBeg = raw[i * 2u];
                    const auto& rEnd = raw[i * 2u + 1u];
                    if (rBeg.available && rEnd.available && rEnd.value >= rBeg.value) {
                        const double durMs =
                            static_cast<double>(rEnd.value - rBeg.value) * ticksToMs;
                        pt.durationMs = std::isfinite(durMs) ? std::max(0.0, durMs) : 0.0;
                        pt.startOffsetMs =
                            (anyValid && rBeg.value >= minTick)
                                ? static_cast<double>(rBeg.value - minTick) * ticksToMs
                                : 0.0;
                        pt.valid = true;
                        totalMs += pt.durationMs;

                        auto it = passEmaMs_.find(pt.name);
                        if (it == passEmaMs_.end()) {
                            passEmaMs_[pt.name] = pt.durationMs;
                            pt.smoothedMs = pt.durationMs;
                        } else {
                            it->second = it->second * 0.85 + pt.durationMs * 0.15;
                            pt.smoothedMs = it->second;
                        }
                    }
                }
                snap.passes.push_back(std::move(pt));
            }

            if (anyValid) {
                snap.valid = true;
                snap.totalGpuMs = totalMs;
                snap.spanGpuMs =
                    (maxTick >= minTick) ? static_cast<double>(maxTick - minTick) * ticksToMs : totalMs;
                if (lastSnapshot_.valid) {
                    snap.smoothedTotalGpuMs =
                        lastSnapshot_.smoothedTotalGpuMs * 0.85 + snap.totalGpuMs * 0.15;
                } else {
                    snap.smoothedTotalGpuMs = snap.totalGpuMs;
                }

                // 写入 Chrome Tracing 历史环
                TraceFrameRecord rec{};
                rec.frameIndex = snap.frameIndex;
                rec.frameStartUs = cumulativeTraceCursorUs_;
                rec.cpuFrameMs = activeCpuFrameMs_;
                rec.passes = snap.passes;
                const double advanceUs = std::max(100.0, snap.spanGpuMs * 1000.0 + 250.0);
                cumulativeTraceCursorUs_ += advanceUs;
                if (traceFrames_.size() >= kMaxTraceFrames) {
                    traceFrames_.erase(traceFrames_.begin());
                }
                traceFrames_.push_back(std::move(rec));

                lastSnapshot_ = std::move(snap);
            }
        }
    }

    slot.inFlight = false;
    slot.passes.clear();
    slot.tokens.clear();
}

void GpuProfiler::BeginFrame(uint64_t frameIndex, double cpuFrameMs) {
    activeSlot_ = nullptr;
    activeFrameIndex_ = frameIndex;
    activeCpuFrameMs_ = cpuFrameMs;

    // 无论本槽是否就绪，先顺带收割所有已完成的历史槽位，确保尽快拿到最新 GPU 耗时
    if (device_ && supported_) {
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            const uint32_t idx = static_cast<uint32_t>((frameIndex + i) % kMaxSlots);
            if (slots_[idx].inFlight) {
                HarvestSlot(slots_[idx]);
            }
        }
    }

    // 记录帧时间历史（供 HUD 波形图显示）
    cpuHistoryMs_[historyHead_] = static_cast<float>(std::max(0.0, cpuFrameMs));
    gpuHistoryMs_[historyHead_] =
        lastSnapshot_.valid ? static_cast<float>(lastSnapshot_.totalGpuMs) : 0.0f;
    historyHead_ = (historyHead_ + 1u) % kHistoryLength;
    if (historyCount_ < kHistoryLength) ++historyCount_;

    if (!IsEnabled()) return;

    FrameSlot& slot = slots_[static_cast<size_t>(frameIndex % kMaxSlots)];
    if (slot.inFlight) {
        // 槽位 GPU 仍在执行中：严禁覆写/重置正在使用的 QueryPool，优雅跳过本帧剖析
        return;
    }

    slot.frameIndex = frameIndex;
    slot.passes.clear();
    slot.tokens.clear();
    activeSlot_ = &slot;
}

void GpuProfiler::PreparePasses(std::span<const std::string> passNames,
                                std::span<const rhi::QueueType> passQueues) {
    if (!activeSlot_ || !device_) return;
    const size_t n = std::min<size_t>(
        std::min(passNames.size(), passQueues.size()), static_cast<size_t>(maxPasses_));
    activeSlot_->passes.clear();
    activeSlot_->passes.reserve(n);

    const bool copySupported = device_->GetCaps().timestampAtBlit;
    for (size_t i = 0; i < n; ++i) {
        PassRecord rec{};
        rec.name = passNames[i];
        rec.queue = passQueues[i];
        rec.queryWritten = (rec.queue != rhi::QueueType::Copy) || copySupported;
        activeSlot_->passes.push_back(std::move(rec));
    }
}

bool GpuProfiler::GetPassQueryRange(uint32_t livePassIdx, rhi::Handle<rhi::QueryPool>& outPool,
                                    uint32_t& outBeginIdx, uint32_t& outEndIdx) const noexcept {
    if (!activeSlot_ || !activeSlot_->queryPool.IsValid()) return false;
    if (livePassIdx >= activeSlot_->passes.size()) return false;
    if (!activeSlot_->passes[livePassIdx].queryWritten) return false;
    outPool = activeSlot_->queryPool;
    outBeginIdx = livePassIdx * 2u;
    outEndIdx = livePassIdx * 2u + 1u;
    return true;
}

void GpuProfiler::EndFrame(std::span<const rhi::SubmissionToken> submittedTokens) {
    if (!activeSlot_) return;
    if (activeSlot_->passes.empty() || submittedTokens.empty()) {
        activeSlot_->passes.clear();
        activeSlot_->tokens.clear();
        activeSlot_ = nullptr;
        return;
    }
    activeSlot_->tokens.assign(submittedTokens.begin(), submittedTokens.end());
    activeSlot_->inFlight = true;
    activeSlot_ = nullptr;
}

std::vector<float> GpuProfiler::GetCpuHistoryMs() const {
    std::vector<float> out;
    out.reserve(historyCount_);
    const uint32_t start = (historyCount_ == kHistoryLength) ? historyHead_ : 0u;
    for (uint32_t i = 0; i < historyCount_; ++i) {
        out.push_back(cpuHistoryMs_[(start + i) % kHistoryLength]);
    }
    return out;
}

std::vector<float> GpuProfiler::GetGpuHistoryMs() const {
    std::vector<float> out;
    out.reserve(historyCount_);
    const uint32_t start = (historyCount_ == kHistoryLength) ? historyHead_ : 0u;
    for (uint32_t i = 0; i < historyCount_; ++i) {
        out.push_back(gpuHistoryMs_[(start + i) % kHistoryLength]);
    }
    return out;
}

std::string GpuProfiler::ExportChromeTraceJson() const {
    std::ostringstream oss;
    oss << "{\"displayTimeUnit\":\"ms\",\"traceEvents\":[\n";
    oss << "  {\"name\":\"process_name\",\"ph\":\"M\",\"pid\":1,\"tid\":0,"
           "\"args\":{\"name\":\"RHI SceneRenderer GPU\"}},\n";
    oss << "  {\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":1,\"tid\":1,"
           "\"args\":{\"name\":\"GPU Graphics\"}},\n";
    oss << "  {\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":1,\"tid\":2,"
           "\"args\":{\"name\":\"GPU AsyncCompute\"}},\n";
    oss << "  {\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":1,\"tid\":3,"
           "\"args\":{\"name\":\"GPU Copy\"}}";

    char numBuf[128]{};
    for (const auto& fr : traceFrames_) {
        for (const auto& p : fr.passes) {
            if (!p.valid) continue;
            const double tsUs = fr.frameStartUs + p.startOffsetMs * 1000.0;
            const double durUs = std::max(0.1, p.durationMs * 1000.0);
            std::snprintf(numBuf, sizeof(numBuf), "%.3f", tsUs);
            std::string tsStr(numBuf);
            std::snprintf(numBuf, sizeof(numBuf), "%.3f", durUs);
            std::string durStr(numBuf);
            std::snprintf(numBuf, sizeof(numBuf), "%.4f", p.durationMs);
            std::string msStr(numBuf);

            oss << ",\n  {\"name\":\"" << EscapeJsonString(p.name) << "\",\"cat\":\""
                << QueueTrackName(p.queue) << "\",\"ph\":\"X\",\"ts\":" << tsStr
                << ",\"dur\":" << durStr << ",\"pid\":1,\"tid\":" << QueueTrackTid(p.queue)
                << ",\"args\":{\"frame\":" << fr.frameIndex << ",\"durationMs\":" << msStr << "}}";
        }
    }
    oss << "\n]}\n";
    return oss.str();
}

}  // namespace renderer::graph
