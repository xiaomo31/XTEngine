#pragma once

#include "engine/rhi/core/types.h"

namespace rhi {

class Fence {
public:
    virtual ~Fence() = default;

    [[nodiscard]] virtual Result Wait(FenceValue value, uint64_t timeoutNs) = 0;
    virtual FenceValue GetCompletedValue() const = 0;
    virtual FenceValue GetLastSignaledValue() const = 0;
};

struct SubmitDesc {
    std::span<CommandList* const> commandLists;
    std::span<const SubmissionToken> waitTokens;
    const char* debugLabel = nullptr;
};

class Queue {
public:
    virtual ~Queue() = default;

    [[nodiscard]] virtual Result Submit(const SubmitDesc&, SubmissionToken* out = nullptr) = 0;
    [[nodiscard]] virtual Result WaitIdle() = 0;

    virtual QueueType GetQueueType() const = 0;
    virtual Fence* GetTimelineFence() = 0;
    virtual FenceValue GetLastSubmittedValue() const = 0;
    virtual FenceValue GetCompletedValue() const = 0;
};

}  // namespace rhi
