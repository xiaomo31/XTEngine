#pragma once

#include "rhi/core/device.h"

namespace rhi::platform {

struct NullSwapChainCreateDesc {
    uint32_t width = 1280;
    uint32_t height = 720;
    uint32_t imageCount = 2;
    Format format = Format::RGBA8Unorm;
    PresentMode presentMode = PresentMode::Fifo;
    bool allowMailbox = false;
    bool allowImmediate = true;
    TextureUsage extraUsage = TextureUsage::None;  // 默认仅 ColorAttachment | Present
};

// 平台适配层唯一出口：创建 Null SwapChain 并经 Device::RegisterSwapChain 注册，所有权移交 Device
[[nodiscard]] Result CreateNullSwapChain(Device& device, const NullSwapChainCreateDesc& desc,
                                         Handle<SwapChain>& out);

// 测试辅助：注入下次 AcquireNextImage / Present 返回 SwapChainOutOfDate（T-37）
void InjectSwapChainOutOfDate(SwapChain& swapChain, bool outOfDate);

}  // namespace rhi::platform
