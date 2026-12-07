#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

#include "engine/rhi/core/device.h"
#include "engine/rhi/platform/vulkan_wsi.h"

namespace rhi::platform {

enum class WindowMode : uint32_t {
    Windowed = 0,          // 普通带边框或自定义无边框窗口
    BorderlessFullscreen,  // 无边框铺满目标显示器（快速 Alt+Tab）
    ExclusiveFullscreen,   // 独占全屏（不支持时自动安全降级至 BorderlessFullscreen）
};

enum class WindowBackend : uint32_t {
    Headless = 0,
    Glfw,
    Sdl2,
    Sfml,
    NativeWin32,
    NativeX11,
    NativeWayland,
    NativeCocoa,
    NativeDrmKms,
    NativeAndroid,
};

struct WindowStateFlags {
    bool focused = true;
    bool minimized = false;
    bool maximized = false;
    bool hovered = false;
    bool pointerLocked = false;
    bool rawMouseActive = false;
    bool hdrActive = false;
    bool decorated = true;
};

struct WindowDesc {
    uint32_t width = 1280;
    uint32_t height = 720;
    const char* title = "RHI Engine Window";
    bool resizable = true;
    uint32_t headlessMaxFrames = 5;  // 仅 Headless 模式有效：跑满指定帧数后自动退出
    const void* iconRgba8 = nullptr;
    uint32_t iconWidth = 0;
    uint32_t iconHeight = 0;
    WindowMode mode = WindowMode::Windowed;
    uint32_t displayIndex = 0;
    bool decorated = true;           // false 时隐藏系统标题栏与装饰控件（C-12）
    bool allowHighDpi = true;        // 启用 HiDPI 物理像素帧缓冲（C-02）
    bool preferHdr = false;          // 支持时优先协商 HDR 表面
    bool inhibitScreensaver = true;  // 运行期阻止系统屏保/休眠
    float initialDpiScale = 1.0f;    // Headless 或测试初始 DPI 倍率
};

struct WindowInputCallbacks {
    std::function<void(uint32_t keyCode, uint32_t modifiers, bool pressed, bool isRepeat)> onKey;
    std::function<void(uint32_t button, uint32_t modifiers, bool pressed, float x, float y)>
        onMouseButton;
    std::function<void(float x, float y)> onCursorPos;
    std::function<void(float rawDx, float rawDy)> onRawMouseDelta;
    std::function<void(float dx, float dy)> onMouseWheel;
};

// 受控平台层窗口宿主抽象：隔离 GLFW / SDL2 / 原生后端 / Headless，禁止在 renderer/ 中包含
class WindowHost {
public:
    virtual ~WindowHost() = default;

    // 基础查询与事件泵
    virtual WindowBackend GetBackend() const = 0;
    virtual void PollEvents() = 0;
    virtual bool ShouldClose() const = 0;

    // 尺寸、DPI 与窗口模式控制
    virtual Extent2D GetFramebufferSize() const = 0;  // 物理像素；最小化返回 {0, 0}
    virtual Extent2D GetLogicalSize() const = 0;      // 逻辑坐标尺寸（DIP）
    virtual float GetDpiScale() const = 0;
    virtual bool ConsumeResized() = 0;
    virtual bool ConsumeSurfaceRecreated() { return false; }
    virtual bool IsSurfaceAvailable() const { return true; }
    virtual WindowStateFlags GetStateFlags() const = 0;
    virtual WindowMode GetWindowMode() const = 0;
    virtual uint32_t GetDisplayIndex() const = 0;
    virtual const char* GetTitle() const = 0;

    [[nodiscard]] virtual Result SetWindowMode(WindowMode mode, uint32_t displayIndex = 0) = 0;
    virtual void SetTitle(const char* title) = 0;

    // 图形表面与原生句柄导出（受控边界）
    virtual std::span<const char* const> GetRequiredVulkanExtensions() const = 0;
    [[nodiscard]] virtual Result CreateVulkanSurface(Device& device, void** outVkSurfaceKHR) = 0;
    virtual NativeWindowDesc GetNativeWindowDesc() const = 0;

    // 平台子系统协同回调与无头/自动化测试状态注入接口
    virtual void RegisterPollCallback(std::function<void()> cb) = 0;
    virtual void RegisterFocusLostCallback(std::function<void()> cb) = 0;
    virtual void RegisterInputCallbacks(WindowInputCallbacks callbacks) = 0;
    virtual void RegisterFileDropCallback(
        std::function<void(std::span<const std::string>)> cb) = 0;
    virtual void SetPointerLockState(bool locked) = 0;
    virtual void SetRawMouseState(bool active) = 0;
    virtual void SetHdrActiveState(bool active) = 0;

    virtual void SimulateResize(uint32_t logicalWidth, uint32_t logicalHeight) = 0;
    virtual void SimulateMinimize(bool minimized) = 0;
    virtual void SimulateDpiScale(float dpiScale) = 0;
    virtual void SimulateFocus(bool focused) = 0;
    virtual void SetExclusiveFullscreenSupported(bool supported) = 0;
};

// 按编译期可用库自动选择 GLFW > SDL2 > Headless（也可通过 RHI_USE_GLFW / RHI_USE_SDL2 指定）
[[nodiscard]] Result CreateWindowHost(const WindowDesc& desc, std::unique_ptr<WindowHost>& out);

}  // namespace rhi::platform
