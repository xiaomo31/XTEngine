#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "rhi/core/device.h"

namespace rhi::platform {

enum class WindowBackend : uint32_t {
    Headless,
    Glfw,
    Sdl2,
};

struct WindowDesc {
    uint32_t width = 1280;
    uint32_t height = 720;
    const char* title = "RHI v1.0 Window";
    bool resizable = true;
    uint32_t headlessMaxFrames = 5;  // 仅 Headless 模式有效：跑满指定帧数后自动退出
};

// 受控平台层窗口宿主抽象：隔离 GLFW / SDL2 / Headless，禁止在 renderer/ 中包含
class WindowHost {
public:
    virtual ~WindowHost() = default;

    virtual WindowBackend GetBackend() const = 0;
    virtual void PollEvents() = 0;
    virtual bool ShouldClose() const = 0;
    virtual Extent2D GetFramebufferSize() const = 0;
    virtual bool ConsumeResized() = 0;

    // 返回 Vulkan Instance 所需 WSI 扩展列表（Headless 返回空）
    virtual std::span<const char* const> GetRequiredVulkanExtensions() const = 0;

    // 从当前窗口与 RHI VulkanDevice 创建 VkSurfaceKHR（Headless 返回 Unsupported）
    [[nodiscard]] virtual Result CreateVulkanSurface(Device& device, void** outVkSurfaceKHR) = 0;
};

// 按编译期可用库自动选择 GLFW > SDL2 > Headless（也可通过 RHI_USE_GLFW / RHI_USE_SDL2 指定）
[[nodiscard]] Result CreateWindowHost(const WindowDesc& desc, std::unique_ptr<WindowHost>& out);

}  // namespace rhi::platform
