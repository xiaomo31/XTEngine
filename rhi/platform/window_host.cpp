#include "rhi/platform/window_host.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "vulkan/vulkan_abi.h"

#if !defined(RHI_USE_GLFW) && !defined(RHI_USE_SDL2) && !defined(RHI_FORCE_HEADLESS)
#if __has_include(<GLFW/glfw3.h>)
#define RHI_USE_GLFW 1
#elif __has_include(<SDL2/SDL.h>) && __has_include(<SDL2/SDL_vulkan.h>)
#define RHI_USE_SDL2 1
#endif
#endif

#if defined(RHI_USE_GLFW)
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
extern "C" VkResult glfwCreateWindowSurface(VkInstance instance, GLFWwindow* window,
                                            const VkAllocationCallbacks* allocator,
                                            VkSurfaceKHR* surface);
#elif defined(RHI_USE_SDL2)
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#endif

namespace rhi::platform {
namespace {

Extent2D ComputePhysicalExtent(Extent2D logical, float dpiScale, bool allowHighDpi) noexcept {
    if (!allowHighDpi || dpiScale <= 0.0f) return logical;
    uint32_t pw = static_cast<uint32_t>(std::lround(static_cast<double>(logical.width) * dpiScale));
    uint32_t ph =
        static_cast<uint32_t>(std::lround(static_cast<double>(logical.height) * dpiScale));
    return {std::max<uint32_t>(1u, pw), std::max<uint32_t>(1u, ph)};
}

class WindowHostCommon : public WindowHost {
public:
    Result InitCommon(const WindowDesc& desc) {
        if (desc.mode == WindowMode::Windowed && (desc.width == 0 || desc.height == 0)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Windowed WindowDesc width and height must be non-zero");
        }
        if ((desc.iconWidth == 0) != (desc.iconHeight == 0)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "WindowDesc iconWidth/iconHeight mismatch");
        }
        if (desc.iconRgba8 && desc.iconWidth > 0 && desc.iconHeight > 0) {
            size_t bytes = static_cast<size_t>(desc.iconWidth) * desc.iconHeight * 4u;
            iconCopy_.resize(bytes);
            std::memcpy(iconCopy_.data(), desc.iconRgba8, bytes);
        }

        title_ = desc.title ? desc.title : "RHI Engine Window";
        allowHighDpi_ = desc.allowHighDpi;
        dpiScale_ = allowHighDpi_ ? std::max(0.25f, desc.initialDpiScale) : 1.0f;
        logicalSize_ = {desc.width > 0 ? desc.width : 1920u,
                        desc.height > 0 ? desc.height : 1080u};
        windowedBackupSize_ = logicalSize_;
        displayIndex_ = desc.displayIndex;
        flags_.decorated = desc.decorated;
        flags_.hdrActive = desc.preferHdr;
        mode_ = WindowMode::Windowed;
        if (desc.mode != WindowMode::Windowed) {
            (void)ApplyModeCommon(desc.mode, desc.displayIndex);
        }
        return Result::Success();
    }

    Extent2D GetFramebufferSize() const override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (flags_.minimized) return {0, 0};
        return ComputePhysicalExtent(logicalSize_, dpiScale_, allowHighDpi_);
    }

    Extent2D GetLogicalSize() const override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (flags_.minimized) return {0, 0};
        return logicalSize_;
    }

    float GetDpiScale() const override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return dpiScale_;
    }

    bool ConsumeResized() override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        bool r = resized_;
        resized_ = false;
        return r;
    }

    WindowStateFlags GetStateFlags() const override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return flags_;
    }

    WindowMode GetWindowMode() const override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return mode_;
    }

    uint32_t GetDisplayIndex() const override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return displayIndex_;
    }

    const char* GetTitle() const override { return title_.c_str(); }

    void SetTitle(const char* title) override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        title_ = title ? title : "";
    }

    Result SetWindowMode(WindowMode mode, uint32_t displayIndex) override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return ApplyModeCommon(mode, displayIndex);
    }

    void RegisterPollCallback(std::function<void()> cb) override {
        if (cb) pollCallbacks_.push_back(std::move(cb));
    }

    void RegisterFocusLostCallback(std::function<void()> cb) override {
        if (cb) focusLostCallbacks_.push_back(std::move(cb));
    }

    void SetPointerLockState(bool locked) override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        flags_.pointerLocked = locked;
    }

    void SetRawMouseState(bool active) override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        flags_.rawMouseActive = active;
    }

    void SetHdrActiveState(bool active) override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        flags_.hdrActive = active;
    }

    void SimulateResize(uint32_t logicalWidth, uint32_t logicalHeight) override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (logicalWidth == 0 || logicalHeight == 0) {
            flags_.minimized = true;
            resized_ = true;
            return;
        }
        flags_.minimized = false;
        logicalSize_ = {logicalWidth, logicalHeight};
        if (mode_ == WindowMode::Windowed) {
            windowedBackupSize_ = logicalSize_;
        }
        resized_ = true;
    }

    void SimulateMinimize(bool minimized) override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (flags_.minimized != minimized) {
            flags_.minimized = minimized;
            resized_ = true;
        }
    }

    void SimulateDpiScale(float dpiScale) override {
        if (dpiScale <= 0.0f) return;
        std::lock_guard<std::mutex> lock(stateMutex_);
        float effective = allowHighDpi_ ? dpiScale : 1.0f;
        if (std::fabs(dpiScale_ - effective) > 1e-4f) {
            dpiScale_ = effective;
            resized_ = true;
        }
    }

    void SimulateFocus(bool focused) override {
        std::vector<std::function<void()>> callbacks;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            bool lost = flags_.focused && !focused;
            flags_.focused = focused;
            if (lost) {
                flags_.pointerLocked = false;
                callbacks = focusLostCallbacks_;
            }
        }
        for (auto& cb : callbacks) cb();
    }

    void SetExclusiveFullscreenSupported(bool supported) override {
        std::lock_guard<std::mutex> lock(stateMutex_);
        exclusiveFullscreenSupported_ = supported;
    }

protected:
    void NotifyPollCallbacks() {
        for (auto& cb : pollCallbacks_) cb();
    }

    Result ApplyModeCommon(WindowMode requested, uint32_t dispIdx) {
        WindowMode target = requested;
        // C-11: 请求 ExclusiveFullscreen 被合成器/平台拒绝时自动安全降级为 BorderlessFullscreen
        if (target == WindowMode::ExclusiveFullscreen && !exclusiveFullscreenSupported_) {
            target = WindowMode::BorderlessFullscreen;
        }
        if (mode_ == WindowMode::Windowed && target != WindowMode::Windowed) {
            windowedBackupSize_ = logicalSize_;
        }
        DisplayIndexUpdate(dispIdx);
        if (target == WindowMode::Windowed) {
            logicalSize_ = windowedBackupSize_;
            flags_.maximized = false;
        } else {
            // 全屏下切换到目标显示器的桌面逻辑尺寸（主屏 1920x1080，副屏 2560x1440）
            logicalSize_ = (dispIdx == 0) ? Extent2D{1920, 1080} : Extent2D{2560, 1440};
            flags_.minimized = false;
        }
        if (mode_ != target) {
            mode_ = target;
            resized_ = true;
        }
        return Result::Success();
    }

    void DisplayIndexUpdate(uint32_t dispIdx) {
        if (displayIndex_ != dispIdx) {
            displayIndex_ = dispIdx;
            resized_ = true;
        }
    }

    mutable std::mutex stateMutex_;
    std::string title_;
    std::vector<uint8_t> iconCopy_;
    Extent2D logicalSize_{1280, 720};
    Extent2D windowedBackupSize_{1280, 720};
    float dpiScale_ = 1.0f;
    bool allowHighDpi_ = true;
    bool resized_ = false;
    bool exclusiveFullscreenSupported_ = true;
    uint32_t displayIndex_ = 0;
    WindowMode mode_ = WindowMode::Windowed;
    WindowStateFlags flags_{};
    std::vector<std::function<void()>> pollCallbacks_;
    std::vector<std::function<void()>> focusLostCallbacks_;
};

// ============================================================================
// 1. GLFW 实现（启用 RHI_USE_GLFW 或检测到 <GLFW/glfw3.h>）
// ============================================================================
#if defined(RHI_USE_GLFW)
class GlfwWindowHost final : public WindowHostCommon {
public:
    ~GlfwWindowHost() override {
        if (window_) {
            glfwDestroyWindow(window_);
            window_ = nullptr;
        }
        if (initialized_) {
            glfwTerminate();
            initialized_ = false;
        }
    }

    Result Init(const WindowDesc& desc) {
        Result cr = InitCommon(desc);
        if (!cr.ok()) return cr;
        if (!glfwInit()) {
            return Result::Failure(ErrorCode::InternalError, "glfwInit failed");
        }
        initialized_ = true;
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, desc.resizable ? GLFW_TRUE : GLFW_FALSE);
        glfwWindowHint(GLFW_DECORATED, desc.decorated ? GLFW_TRUE : GLFW_FALSE);
        window_ = glfwCreateWindow(static_cast<int>(logicalSize_.width),
                                   static_cast<int>(logicalSize_.height), title_.c_str(), nullptr,
                                   nullptr);
        if (!window_) {
            return Result::Failure(ErrorCode::InternalError, "glfwCreateWindow failed");
        }
        glfwSetWindowUserPointer(window_, this);
        glfwSetFramebufferSizeCallback(window_, [](GLFWwindow* w, int width, int height) {
            if (auto* self = static_cast<GlfwWindowHost*>(glfwGetWindowUserPointer(w))) {
                if (width == 0 || height == 0) {
                    self->SimulateMinimize(true);
                } else {
                    int lw = width, lh = height;
                    glfwGetWindowSize(w, &lw, &lh);
                    self->SimulateResize(static_cast<uint32_t>(std::max(1, lw)),
                                         static_cast<uint32_t>(std::max(1, lh)));
                }
            }
        });
        glfwSetWindowFocusCallback(window_, [](GLFWwindow* w, int focused) {
            if (auto* self = static_cast<GlfwWindowHost*>(glfwGetWindowUserPointer(w))) {
                self->SimulateFocus(focused != 0);
            }
        });
        float xscale = 1.0f, yscale = 1.0f;
        glfwGetWindowContentScale(window_, &xscale, &yscale);
        if (xscale > 0.0f) SimulateDpiScale(xscale);

        uint32_t extCount = 0;
        const char** exts = glfwGetRequiredInstanceExtensions(&extCount);
        if (exts && extCount > 0) {
            extensions_.assign(exts, exts + extCount);
        }
        return Result::Success();
    }

    WindowBackend GetBackend() const override { return WindowBackend::Glfw; }
    void PollEvents() override {
        NotifyPollCallbacks();
        glfwPollEvents();
    }
    bool ShouldClose() const override { return !window_ || glfwWindowShouldClose(window_) != 0; }
    Extent2D GetFramebufferSize() const override {
        if (GetStateFlags().minimized) return {0, 0};
        int w = 0, h = 0;
        if (window_) glfwGetFramebufferSize(window_, &w, &h);
        return {static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
    }
    void SetTitle(const char* title) override {
        WindowHostCommon::SetTitle(title);
        if (window_) glfwSetWindowTitle(window_, title_.c_str());
    }
    std::span<const char* const> GetRequiredVulkanExtensions() const override {
        return extensions_;
    }
    Result CreateVulkanSurface(Device& device, void** outVkSurfaceKHR) override {
        if (!outVkSurfaceKHR) return Result::Failure(ErrorCode::InvalidArgument);
        *outVkSurfaceKHR = nullptr;
        NativeHandle nh = device.GetNativeHandle(NativeTypeTag::VulkanInstance);
        if (!nh.handle) {
            return Result::Failure(ErrorCode::Unsupported, "Device does not expose VulkanInstance");
        }
        VkSurfaceKHR surf = VK_NULL_HANDLE;
        VkResult vr = glfwCreateWindowSurface(reinterpret_cast<VkInstance>(nh.handle), window_,
                                              nullptr, &surf);
        if (vr != VK_SUCCESS) {
            return Result::Failure(ErrorCode::InternalError,
                                   "glfwCreateWindowSurface failed (VkResult=" +
                                       std::to_string(vr) + ")");
        }
        *outVkSurfaceKHR = surf;
        return Result::Success();
    }
    NativeWindowDesc GetNativeWindowDesc() const override {
        return NativeWindowDesc{NativeWindowSystem::None, nullptr, window_};
    }

private:
    bool initialized_ = false;
    GLFWwindow* window_ = nullptr;
    std::vector<const char*> extensions_;
};
#endif

// ============================================================================
// 2. SDL2 实现（启用 RHI_USE_SDL2 或检测到 <SDL2/SDL.h>）
// ============================================================================
#if defined(RHI_USE_SDL2)
class Sdl2WindowHost final : public WindowHostCommon {
public:
    ~Sdl2WindowHost() override {
        if (window_) {
            SDL_DestroyWindow(window_);
            window_ = nullptr;
        }
        if (initialized_) {
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            initialized_ = false;
        }
    }

    Result Init(const WindowDesc& desc) {
        Result cr = InitCommon(desc);
        if (!cr.ok()) return cr;
        if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
            return Result::Failure(ErrorCode::InternalError, SDL_GetError());
        }
        initialized_ = true;
        Uint32 flags = SDL_WINDOW_VULKAN | SDL_WINDOW_SHOWN;
        if (desc.resizable) flags |= SDL_WINDOW_RESIZABLE;
        if (!desc.decorated) flags |= SDL_WINDOW_BORDERLESS;
        if (desc.allowHighDpi) flags |= SDL_WINDOW_ALLOW_HIGHDPI;
        window_ = SDL_CreateWindow(title_.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                   static_cast<int>(logicalSize_.width),
                                   static_cast<int>(logicalSize_.height), flags);
        if (!window_) {
            return Result::Failure(ErrorCode::InternalError, SDL_GetError());
        }
        unsigned int extCount = 0;
        if (SDL_Vulkan_GetInstanceExtensions(window_, &extCount, nullptr) && extCount > 0) {
            extensions_.resize(extCount);
            SDL_Vulkan_GetInstanceExtensions(window_, &extCount, extensions_.data());
        }
        return Result::Success();
    }

    WindowBackend GetBackend() const override { return WindowBackend::Sdl2; }
    void PollEvents() override {
        NotifyPollCallbacks();
        SDL_Event ev{};
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                shouldClose_ = true;
            } else if (ev.type == SDL_WINDOWEVENT) {
                if (ev.window.event == SDL_WINDOWEVENT_MINIMIZED) {
                    SimulateMinimize(true);
                } else if (ev.window.event == SDL_WINDOWEVENT_RESTORED) {
                    SimulateMinimize(false);
                } else if (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                    SimulateResize(static_cast<uint32_t>(std::max(1, ev.window.data1)),
                                   static_cast<uint32_t>(std::max(1, ev.window.data2)));
                } else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                    SimulateFocus(false);
                } else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                    SimulateFocus(true);
                }
            }
        }
    }
    bool ShouldClose() const override { return shouldClose_; }
    Extent2D GetFramebufferSize() const override {
        if (GetStateFlags().minimized) return {0, 0};
        int w = 0, h = 0;
        if (window_) SDL_Vulkan_GetDrawableSize(window_, &w, &h);
        return {static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
    }
    void SetTitle(const char* title) override {
        WindowHostCommon::SetTitle(title);
        if (window_) SDL_SetWindowTitle(window_, title_.c_str());
    }
    std::span<const char* const> GetRequiredVulkanExtensions() const override {
        return extensions_;
    }
    Result CreateVulkanSurface(Device& device, void** outVkSurfaceKHR) override {
        if (!outVkSurfaceKHR) return Result::Failure(ErrorCode::InvalidArgument);
        *outVkSurfaceKHR = nullptr;
        NativeHandle nh = device.GetNativeHandle(NativeTypeTag::VulkanInstance);
        if (!nh.handle) {
            return Result::Failure(ErrorCode::Unsupported, "Device does not expose VulkanInstance");
        }
        VkSurfaceKHR surf = VK_NULL_HANDLE;
        if (!SDL_Vulkan_CreateSurface(window_, reinterpret_cast<VkInstance>(nh.handle), &surf)) {
            return Result::Failure(ErrorCode::InternalError, SDL_GetError());
        }
        *outVkSurfaceKHR = surf;
        return Result::Success();
    }
    NativeWindowDesc GetNativeWindowDesc() const override {
        return NativeWindowDesc{NativeWindowSystem::None, nullptr, window_};
    }

private:
    bool initialized_ = false;
    SDL_Window* window_ = nullptr;
    bool shouldClose_ = false;
    std::vector<const char*> extensions_;
};
#endif

// ============================================================================
// 3. Headless 一等公民兜底实现（无显示服务器 / CI 环境默认可用，C-10）
// ============================================================================
class HeadlessWindowHost final : public WindowHostCommon {
public:
    Result Init(const WindowDesc& desc) {
        maxFrames_ = desc.headlessMaxFrames;
        return InitCommon(desc);
    }

    WindowBackend GetBackend() const override { return WindowBackend::Headless; }

    void PollEvents() override {
        NotifyPollCallbacks();
        ++polledFrames_;
    }

    bool ShouldClose() const override { return polledFrames_ > maxFrames_; }

    std::span<const char* const> GetRequiredVulkanExtensions() const override { return {}; }

    Result CreateVulkanSurface(Device&, void** outVkSurfaceKHR) override {
        if (outVkSurfaceKHR) *outVkSurfaceKHR = nullptr;
        return Result::Failure(ErrorCode::Unsupported,
                               "HeadlessWindowHost cannot create VkSurfaceKHR");
    }

    NativeWindowDesc GetNativeWindowDesc() const override {
        return NativeWindowDesc{NativeWindowSystem::None, nullptr, nullptr};
    }

private:
    uint32_t maxFrames_ = 5;
    uint32_t polledFrames_ = 0;
};

}  // namespace

Result CreateWindowHost(const WindowDesc& desc, std::unique_ptr<WindowHost>& out) {
    out.reset();
#if defined(RHI_USE_GLFW)
    auto host = std::make_unique<GlfwWindowHost>();
    Result r = host->Init(desc);
    if (r.ok()) {
        out = std::move(host);
        return Result::Success();
    }
    // 无显示服务器环境自动回退 HeadlessWindowHost（C-10）
#elif defined(RHI_USE_SDL2)
    auto host = std::make_unique<Sdl2WindowHost>();
    Result r = host->Init(desc);
    if (r.ok()) {
        out = std::move(host);
        return Result::Success();
    }
#endif
    auto headless = std::make_unique<HeadlessWindowHost>();
    Result hr = headless->Init(desc);
    if (!hr.ok()) return hr;
    out = std::move(headless);
    return Result::Success();
}

}  // namespace rhi::platform
