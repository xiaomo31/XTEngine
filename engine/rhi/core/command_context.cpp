#include "engine/rhi/core/command_context.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace rhi {
namespace {

struct PoolKey {
    QueueType queueType = QueueType::Graphics;
    CommandListLevel level = CommandListLevel::Primary;
    AutomaticBarrierMode automaticBarriers = AutomaticBarrierMode::Inherit;
    bool enableDebugLabels = true;
    std::vector<Format> colorFormats;
    Format depthFormat = Format::Undefined;
    uint32_t sampleCount = 1;
    bool depthReadOnly = false;
    Rect renderArea{};

    bool operator==(const PoolKey& o) const {
        return queueType == o.queueType && level == o.level &&
               automaticBarriers == o.automaticBarriers &&
               enableDebugLabels == o.enableDebugLabels && colorFormats == o.colorFormats &&
               depthFormat == o.depthFormat && sampleCount == o.sampleCount &&
               depthReadOnly == o.depthReadOnly && renderArea == o.renderArea;
    }
};

struct PoolKeyHash {
    size_t operator()(const PoolKey& k) const noexcept {
        size_t h = static_cast<size_t>(k.queueType) * 1315423911u;
        h ^= static_cast<size_t>(k.level) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.automaticBarriers) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.enableDebugLabels) + 0x9e3779b9 + (h << 6) + (h >> 2);
        for (Format f : k.colorFormats) {
            h ^= static_cast<size_t>(f) + 0x9e3779b9 + (h << 6) + (h >> 2);
        }
        h ^= static_cast<size_t>(k.depthFormat) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.sampleCount) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.depthReadOnly) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.renderArea.x) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.renderArea.y) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.renderArea.width) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.renderArea.height) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};

PoolKey MakeKey(const CommandListDesc& desc) {
    PoolKey k{};
    k.queueType = desc.queueType;
    k.level = desc.level;
    k.automaticBarriers = desc.automaticBarriers;
    k.enableDebugLabels = desc.enableDebugLabels;
    if (desc.level == CommandListLevel::Secondary && desc.inheritance) {
        k.colorFormats.assign(desc.inheritance->colorFormats.begin(),
                              desc.inheritance->colorFormats.end());
        k.depthFormat = desc.inheritance->depthStencilFormat;
        k.sampleCount = desc.inheritance->sampleCount;
        k.depthReadOnly = desc.inheritance->depthReadOnly;
        k.renderArea = desc.inheritance->renderArea;
    }
    return k;
}

class CommandContextImpl final : public CommandContext {
public:
    CommandContextImpl(Device& device, const CommandPoolDesc& desc)
        : device_(device), defaultDesc_(desc) {
        if (desc.debugName) debugName_ = desc.debugName;
    }

    ~CommandContextImpl() override { Shutdown(); }

    Result PreallocateInitial() {
        if (defaultDesc_.level != CommandListLevel::Primary || defaultDesc_.initialCapacity == 0) {
            return Result::Success();
        }
        CommandListDesc clDesc{};
        clDesc.queueType = defaultDesc_.queueType;
        clDesc.automaticBarriers = defaultDesc_.automaticBarriers;
        clDesc.debugName = debugName_.empty() ? nullptr : debugName_.c_str();
        clDesc.level = CommandListLevel::Primary;
        PoolKey key = MakeKey(clDesc);

        for (uint32_t i = 0; i < defaultDesc_.initialCapacity; ++i) {
            Handle<CommandList> h{};
            Result r = device_.CreateCommandList(clDesc, h);
            if (!r.ok()) return r;
            ownedHandles_.push_back(h);
            freePools_[key].push_back(h);
            ++stats_.allocatedPrimary;
        }
        return Result::Success();
    }

    Result BeginFrame(uint64_t frameIndex) override {
        if (isShutdown_) {
            return Result::Failure(ErrorCode::InvalidState, "CommandContext is shut down");
        }
        currentFrame_ = frameIndex;

        std::vector<InFlightEntry> remaining;
        remaining.reserve(inFlight_.size());
        for (const auto& entry : inFlight_) {
            bool ready = !entry.token.IsValid() || device_.IsTokenComplete(entry.token);
            if (!ready) {
                remaining.push_back(entry);
                continue;
            }
            CommandList* cl = device_.GetCommandList(entry.handle);
            if (!cl) continue;
            if (cl->GetState() != CommandListState::ReadyForBegin) {
                Result r = cl->Reset();
                if (!r.ok()) {
                    remaining.push_back(entry);
                    continue;
                }
            }
            freePools_[entry.key].push_back(entry.handle);
        }
        inFlight_ = std::move(remaining);
        stats_.inFlightCount = inFlight_.size();
        return Result::Success();
    }

    Result AcquireCommandList(const CommandListDesc& desc, Handle<CommandList>& out) override {
        out = {};
        if (isShutdown_) {
            return Result::Failure(ErrorCode::InvalidState, "CommandContext is shut down");
        }

        CommandListDesc resolved = desc;
        if (resolved.automaticBarriers == AutomaticBarrierMode::Inherit &&
            defaultDesc_.automaticBarriers != AutomaticBarrierMode::Inherit) {
            resolved.automaticBarriers = defaultDesc_.automaticBarriers;
        }

        PoolKey key = MakeKey(resolved);
        auto it = freePools_.find(key);
        if (it != freePools_.end() && !it->second.empty()) {
            Handle<CommandList> h = it->second.back();
            it->second.pop_back();
            CommandList* cl = device_.GetCommandList(h);
            if (cl && cl->GetState() == CommandListState::ReadyForBegin) {
                checkedOut_[h.index] = {h, key};
                ++stats_.poolHits;
                out = h;
                return Result::Success();
            }
        }

        Handle<CommandList> created{};
        Result r = device_.CreateCommandList(resolved, created);
        if (!r.ok()) return r;

        ownedHandles_.push_back(created);
        checkedOut_[created.index] = {created, key};
        ++stats_.poolMisses;
        stats_.commandListPoolMisses = stats_.poolMisses;
        if (resolved.level == CommandListLevel::Primary) {
            ++stats_.allocatedPrimary;
        } else {
            ++stats_.allocatedSecondary;
        }
        out = created;
        return Result::Success();
    }

    Result AcquireSecondaryCommandList(const RenderPassInheritanceDesc& inheritance,
                                       Handle<CommandList>& out) override {
        CommandListDesc desc{};
        desc.queueType = QueueType::Graphics;
        desc.automaticBarriers = defaultDesc_.automaticBarriers;
        desc.debugName = debugName_.empty() ? nullptr : debugName_.c_str();
        desc.level = CommandListLevel::Secondary;
        desc.inheritance = &inheritance;
        return AcquireCommandList(desc, out);
    }

    Result FinalizeAndTrack(Handle<CommandList> cmd, const SubmissionToken& token) override {
        if (isShutdown_) {
            return Result::Failure(ErrorCode::InvalidState, "CommandContext is shut down");
        }
        auto it = checkedOut_.find(cmd.index);
        if (it == checkedOut_.end() || it->second.handle != cmd) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "CommandList was not acquired from this CommandContext");
        }
        CommandList* cl = device_.GetCommandList(cmd);
        if (!cl) {
            checkedOut_.erase(it);
            return Result::Failure(ErrorCode::InvalidArgument, "Stale CommandList handle");
        }
        CommandListState st = cl->GetState();
        if (st == CommandListState::Recording || st == CommandListState::InsideRenderPass) {
            return Result::Failure(
                ErrorCode::InvalidState,
                "FinalizeAndTrack requires CommandList to be Ended/Submitted before tracking");
        }

        PoolKey key = it->second.key;
        checkedOut_.erase(it);
        inFlight_.push_back(InFlightEntry{cmd, std::move(key), token});
        stats_.inFlightCount = inFlight_.size();
        return Result::Success();
    }

    CommandContextStats GetStats() const override { return stats_; }

    void Shutdown() override {
        if (isShutdown_) return;
        isShutdown_ = true;
        checkedOut_.clear();
        inFlight_.clear();
        freePools_.clear();
        for (Handle<CommandList> h : ownedHandles_) {
            (void)device_.Destroy(h);
        }
        ownedHandles_.clear();
        stats_.inFlightCount = 0;
    }

private:
    struct CheckedOutEntry {
        Handle<CommandList> handle;
        PoolKey key;
    };

    struct InFlightEntry {
        Handle<CommandList> handle;
        PoolKey key;
        SubmissionToken token;
    };

    Device& device_;
    CommandPoolDesc defaultDesc_{};
    std::string debugName_;
    uint64_t currentFrame_ = 0;
    bool isShutdown_ = false;

    std::vector<Handle<CommandList>> ownedHandles_;
    std::unordered_map<PoolKey, std::vector<Handle<CommandList>>, PoolKeyHash> freePools_;
    std::unordered_map<uint32_t, CheckedOutEntry> checkedOut_;
    std::vector<InFlightEntry> inFlight_;
    CommandContextStats stats_{};
};

}  // namespace

Result CreateCommandContext(Device& device, const CommandPoolDesc& desc,
                            std::unique_ptr<CommandContext>& out) {
    out.reset();
    if (desc.level == CommandListLevel::Secondary && desc.queueType != QueueType::Graphics) {
        return Result::Failure(ErrorCode::Unsupported,
                               "Secondary CommandPoolDesc requires Graphics queue");
    }
    auto impl = std::make_unique<CommandContextImpl>(device, desc);
    Result r = impl->PreallocateInitial();
    if (!r.ok()) return r;
    out = std::move(impl);
    return Result::Success();
}

}  // namespace rhi
