#include "rhi/platform/window_host.h"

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
// 当未使用系统 vulkan.h 时，显式声明 glfwCreateWindowSurface（遵循官方 ABI）
extern "C" VkResult glfwCreateWindowSurface(VkInstance instance, GLFWwindow* window,
                                            const VkAllocationCallbacks* allocator,
                                            VkSurfaceKHR* surface);
#elif defined(RHI_USE_SDL2)
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#endif

namespace rhi::platform {

// ============================================================================
// 1. GLFW 实现（启用 RHI_USE_GLFW 或检测到 <GLFW/glfw3.h>）
// ============================================================================
#if defined(RHI_USE_GLFW)
class GlfwWindowHost : public WindowHost {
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
        if (!glfwInit()) {
            return Result::Failure(ErrorCode::InternalError, "glfwInit failed");
        }
        initialized_ = true;
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, desc.resizable ? GLFW_TRUE : GLFW_FALSE);
        window_ = glfwCreateWindow(static_cast<int>(desc.width), static_cast<int>(desc.height),
                                   desc.title ? desc.title : "RHI", nullptr, nullptr);
        if (!window_) {
            return Result::Failure(ErrorCode::InternalError, "glfwCreateWindow failed");
        }
        glfwSetWindowUserPointer(window_, this);
        glfwSetFramebufferSizeCallback(window_, [](GLFWwindow* w, int, int) {
            if (auto* self = static_cast<GlfwWindowHost*>(glfwGetWindowUserPointer(w))) {
                self->resized_ = true;
            }
        });
        uint32_t extCount = 0;
        const char** exts = glfwGetRequiredInstanceExtensions(&extCount);
        if (exts && extCount > 0) {
            extensions_.assign(exts, exts + extCount);
        }
        return Result::Success();
    }

    WindowBackend GetBackend() const override { return WindowBackend::Glfw; }
    void PollEvents() override { glfwPollEvents(); }
    bool ShouldClose() const override { return !window_ || glfwWindowShouldClose(window_) != 0; }
    Extent2D GetFramebufferSize() const override {
        int w = 0, h = 0;
        if (window_) glfwGetFramebufferSize(window_, &w, &h);
        return {static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
    }
    bool ConsumeResized() override {
        bool r = resized_;
        resized_ = false;
        return r;
    }
    std::span<const char* const> GetRequiredVulkanExtensions() const override { return extensions_; }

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
                                   "glfwCreateWindowSurface failed (VkResult=" + std::to_string(vr) +
                                       ")");
        }
        *outVkSurfaceKHR = surf;
        return Result::Success();
    }

private:
    bool initialized_ = false;
    GLFWwindow* window_ = nullptr;
    bool resized_ = false;
    std::vector<const char*> extensions_;
};
#endif

// ============================================================================
// 2. SDL2 实现（启用 RHI_USE_SDL2 或检测到 <SDL2/SDL.h>）
// ============================================================================
#if defined(RHI_USE_SDL2)
class Sdl2WindowHost : public WindowHost {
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
        if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
            return Result::Failure(ErrorCode::InternalError, SDL_GetError());
        }
        initialized_ = true;
        Uint32 flags = SDL_WINDOW_VULKAN | SDL_WINDOW_SHOWN;
        if (desc.resizable) flags |= SDL_WINDOW_RESIZABLE;
        window_ = SDL_CreateWindow(desc.title ? desc.title : "RHI", SDL_WINDOWPOS_CENTERED,
                                   SDL_WINDOWPOS_CENTERED, static_cast<int>(desc.width),
                                   static_cast<int>(desc.height), flags);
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
        SDL_Event ev{};
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                shouldClose_ = true;
            } else if (ev.type == SDL_WINDOWEVENT &&
                       (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                        ev.window.event == SDL_WINDOWEVENT_MINIMIZED ||
                        ev.window.event == SDL_WINDOWEVENT_RESTORED)) {
                resized_ = true;
            }
        }
    }
    bool ShouldClose() const override { return shouldClose_; }
    Extent2D GetFramebufferSize() const override {
        int w = 0, h = 0;
        if (window_) SDL_Vulkan_GetDrawableSize(window_, &w, &h);
        return {static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
    }
    bool ConsumeResized() override {
        bool r = resized_;
        resized_ = false;
        return r;
    }
    std::span<const char* const> GetRequiredVulkanExtensions() const override { return extensions_; }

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

private:
    bool initialized_ = false;
    SDL_Window* window_ = nullptr;
    bool shouldClose_ = false;
    bool resized_ = false;
    std::vector<const char*> extensions_;
};
#endif

// ============================================================================
// 3. Headless 兜底实现（无显示服务器 / CI 环境默认可用）
// ============================================================================
class HeadlessWindowHost : public WindowHost {
public:
    explicit HeadlessWindowHost(const WindowDesc& desc)
        : size_{desc.width, desc.height}, maxFrames_(desc.headlessMaxFrames) {}

    WindowBackend GetBackend() const override { return WindowBackend::Headless; }
    void PollEvents() override { ++polledFrames_; }
    bool ShouldClose() const override { return polledFrames_ > maxFrames_; }
    Extent2D GetFramebufferSize() const override { return size_; }
    bool ConsumeResized() override { return false; }
    std::span<const char* const> GetRequiredVulkanExtensions() const override { return {}; }
    Result CreateVulkanSurface(Device&, void** outVkSurfaceKHR) override {
        if (outVkSurfaceKHR) *outVkSurfaceKHR = nullptr;
        return Result::Failure(ErrorCode::Unsupported,
                               "HeadlessWindowHost cannot create VkSurfaceKHR");
    }

private:
    Extent2D size_{};
    uint32_t maxFrames_ = 5;
    uint32_t polledFrames_ = 0;
};

Result CreateWindowHost(const WindowDesc& desc, std::unique_ptr<WindowHost>& out) {
    out.reset();
#if defined(RHI_USE_GLFW)
    auto host = std::make_unique<GlfwWindowHost>();
    Result r = host->Init(desc);
    if (!r.ok()) return r;
    out = std::move(host);
    return Result::Success();
#elif defined(RHI_USE_SDL2)
    auto host = std::make_unique<Sdl2WindowHost>();
    Result r = host->Init(desc);
    if (!r.ok()) return r;
    out = std::move(host);
    return Result::Success();
#else
    out = std::make_unique<HeadlessWindowHost>(desc);
    return Result::Success();
#endif
}

}  // namespace rhi::platform
