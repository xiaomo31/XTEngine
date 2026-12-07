#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "engine/rhi/core/device.h"

namespace rhi::null_backend {

// 供契约测试观察 Null 后端提交期发射的屏障记录
struct EmittedBarrier {
    enum class ResourceKind : uint8_t { Buffer, Texture, AccelerationStructure, GlobalAs };
    ResourceKind kind = ResourceKind::Buffer;
    uint32_t resourceSlot = 0;
    uint32_t mip = 0;
    uint32_t arrayLayer = 0;
    ResourceState before = ResourceState::Undefined;
    ResourceState after = ResourceState::Undefined;
    bool isAliasingBarrier = false;
    bool isExecutionOrUavBarrier = false;
    bool isManual = false;
};

// Null 后端默认完整 Caps（可通过测试钩子覆盖，用于 T-07、T-30 等负例测试）
Caps MakeDefaultNullCaps();

// 线程局部或进程级测试覆写：仅影响下一次 CreateDevice(Null)，传入 std::nullopt 恢复默认
void SetNullCapsOverride(std::optional<Caps> overrideCaps);

// 控制 Null 队列是否自动推进完成水位（默认 true；置 false 后可手动 AdvanceQueueCompleted 测试 T-06/T-19/T-31）
void SetAutoCompleteSubmissions(Device& device, bool enabled);
void AdvanceQueueCompleted(Device& device, QueueType queueType, FenceValue completedValue);

// 注入设备丢失（T-16）或内部致命错误
void InjectDeviceLost(Device& device, ErrorCode fatalCode = ErrorCode::DeviceLost);

// 注入下次提交在提交期校验失败，用于验证 C-47 / T-32 全局状态表回滚
void InjectNextSubmitFailure(Device& device, bool fail);

// 读取最近一次 Submit 发射的屏障序列（T-04 / T-33）
std::vector<EmittedBarrier> GetLastSubmitBarriers(const Device& device);

// 读取指定 Buffer 的模拟底层字节内容（T-05 / T-40）
std::vector<std::byte> ReadNullBufferBytes(const Device& device, Handle<Buffer> buffer);

// 读取指定 Texture 模拟底层字节内容（T-09）
std::vector<std::byte> ReadNullTextureBytes(const Device& device, Handle<Texture> texture);

// 统计当前尚未真正释放的 PendingDelete 对象数（T-06 / T-19）
size_t GetPendingDeleteCount(const Device& device);

// 获取指定 CommandList 录制完成的 IR 命令条数（T-32）
size_t GetRecordedIrCommandCount(const CommandList& list);

// 获取指定 CommandList 当前动态状态快照（T-21）
struct DynamicStateSnapshot {
    Viewport viewport{};
    Rect scissor{};
    uint8_t stencilRef = 0;
    float blendConstants[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};
DynamicStateSnapshot GetCommandListDynamicState(const CommandList& list);

// 测试辅助：注入下次 AcquireNextImage / Present 返回 SwapChainOutOfDate（T-37）
void InjectSwapChainOutOfDate(SwapChain& swapChain, bool outOfDate);
void SetNullSwapChainPresentModeSupport(SwapChain& swapChain, bool allowMailbox,
                                        bool allowImmediate);

}  // namespace rhi::null_backend
