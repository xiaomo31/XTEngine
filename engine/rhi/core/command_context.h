#pragma once

#include <cstdint>
#include <memory>

#include "engine/rhi/core/command_list.h"
#include "engine/rhi/core/device.h"

namespace rhi {

struct CommandPoolDesc {
    QueueType queueType = QueueType::Graphics;
    CommandListLevel level = CommandListLevel::Primary;
    AutomaticBarrierMode automaticBarriers = AutomaticBarrierMode::Inherit;
    uint32_t initialCapacity = 4;
    const char* debugName = nullptr;
};

struct CommandContextStats {
    uint64_t poolHits = 0;
    uint64_t poolMisses = 0;
    uint64_t commandListPoolMisses = 0;
    uint64_t allocatedPrimary = 0;
    uint64_t allocatedSecondary = 0;
    uint64_t inFlightCount = 0;
};

class CommandContext {
public:
    virtual ~CommandContext() = default;

    // 帧开始时回收已完成 SubmissionToken 的命令列表，准备本帧可用槽位
    [[nodiscard]] virtual Result BeginFrame(uint64_t frameIndex) = 0;

    // 从持久化池中分配或复用一个处于 ReadyForBegin 状态的 CommandList
    [[nodiscard]] virtual Result AcquireCommandList(const CommandListDesc& desc,
                                                    Handle<CommandList>& out) = 0;

    // 分配用于 RenderPass 内多线程并行录制的次级命令列表
    [[nodiscard]] virtual Result AcquireSecondaryCommandList(
        const RenderPassInheritanceDesc& inheritance, Handle<CommandList>& out) = 0;

    // 将本上下文录制并提交完成的命令列表归还跟踪队列，并绑定完成水位
    [[nodiscard]] virtual Result FinalizeAndTrack(Handle<CommandList> cmd,
                                                  const SubmissionToken& token) = 0;

    virtual CommandContextStats GetStats() const = 0;
    virtual void Shutdown() = 0;
};

[[nodiscard]] Result CreateCommandContext(Device& device, const CommandPoolDesc& desc,
                                          std::unique_ptr<CommandContext>& out);

}  // namespace rhi
