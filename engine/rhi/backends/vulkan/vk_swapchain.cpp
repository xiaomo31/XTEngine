#include "engine/rhi/backends/vulkan/vk_internal.h"

#include <algorithm>
#include <vector>

namespace rhi::vulkan_backend {

class VulkanSwapChainImpl : public SwapChain {
public:
    VulkanSwapChainImpl(VulkanDevice* device, VkSurfaceKHR surface, const SwapChainDesc& desc)
        : device_(device),
          surface_(surface),
          ownsSurface_(desc.ownsSurface),
          format_(desc.format == Format::Undefined ? Format::BGRA8Unorm : desc.format),
          extent_{desc.width, desc.height},
          requestedImageCount_(desc.imageCount),
          presentMode_(desc.presentMode),
          extraUsage_(desc.extraUsage),
          scQueueId_(device->AllocateSwapChainQueueId()) {}

    ~VulkanSwapChainImpl() override {
        if (device_ && device_->GetVkDevice() && device_->Dp().vkDeviceWaitIdle) {
            device_->Dp().vkDeviceWaitIdle(device_->GetVkDevice());
        }
        DestroySwapChainObjects();
        if (ownsSurface_ && surface_ && device_ && device_->GetVkInstance() &&
            device_->Ip().vkDestroySurfaceKHR) {
            device_->Ip().vkDestroySurfaceKHR(device_->GetVkInstance(), surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
    }

    void SetHandle(Handle<SwapChain> h) { handle_ = h; }

    Result QuerySurfaceCapabilitiesAndModes() {
        const auto& ip = device_->Ip();
        VkPhysicalDevice pd = device_->GetVkPhysicalDevice();

        // 1. 查询支持的 PresentMode（C-52：不支持的模式严格返回 Unsupported）
        supportedPresentModes_.clear();
        if (ip.vkGetPhysicalDeviceSurfacePresentModesKHR) {
            uint32_t pmCount = 0;
            VkResult vr = ip.vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface_, &pmCount, nullptr);
            if (vr == VK_SUCCESS && pmCount > 0) {
                supportedPresentModes_.resize(pmCount);
                ip.vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface_, &pmCount,
                                                             supportedPresentModes_.data());
            }
        }
        if (supportedPresentModes_.empty()) {
            supportedPresentModes_.push_back(VK_PRESENT_MODE_FIFO_KHR);
        }
        if (!IsPresentModeSupported(presentMode_)) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "Requested PresentMode unsupported by surface (C-52)");
        }

        // 1.5 查询 Surface 支持的像素格式（适配 Adreno/Android 等优先 RGBA8Unorm 的表面）
        if (ip.vkGetPhysicalDeviceSurfaceFormatsKHR) {
            uint32_t fmtCount = 0;
            if (ip.vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface_, &fmtCount, nullptr) == VK_SUCCESS &&
                fmtCount > 0) {
                std::vector<VkSurfaceFormatKHR> sfmts(fmtCount);
                ip.vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface_, &fmtCount, sfmts.data());
                VkFormat wanted = ToVkFormat(format_);
                bool found = false;
                for (const auto& sf : sfmts) {
                    if (sf.format == wanted) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    for (const auto& sf : sfmts) {
                        if (sf.format == VK_FORMAT_B8G8R8A8_UNORM) { format_ = Format::BGRA8Unorm; found = true; break; }
                        if (sf.format == VK_FORMAT_R8G8B8A8_UNORM) { format_ = Format::RGBA8Unorm; found = true; break; }
                        if (sf.format == VK_FORMAT_B8G8R8A8_SRGB) { format_ = Format::BGRA8UnormSrgb; found = true; break; }
                        if (sf.format == VK_FORMAT_R8G8B8A8_SRGB) { format_ = Format::RGBA8UnormSrgb; found = true; break; }
                    }
                }
            }
        }

        // 2. 查询 SurfaceCapabilities 并按硬件约束钳制尺寸与图像数量
        if (ip.vkGetPhysicalDeviceSurfaceCapabilitiesKHR) {
            VkSurfaceCapabilitiesKHR caps{};
            VkResult vr = ip.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface_, &caps);
            if (vr != VK_SUCCESS) {
                return VkResultToRhi(vr, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
            }
            if (caps.currentExtent.width != 0xFFFFFFFFu && caps.currentExtent.height != 0xFFFFFFFFu) {
                extent_ = {caps.currentExtent.width, caps.currentExtent.height};
            } else {
                extent_.width = std::clamp(extent_.width, caps.minImageExtent.width,
                                           caps.maxImageExtent.width);
                extent_.height = std::clamp(extent_.height, caps.minImageExtent.height,
                                            caps.maxImageExtent.height);
            }
            requestedImageCount_ = std::max(requestedImageCount_, caps.minImageCount);
            if (caps.maxImageCount > 0) {
                requestedImageCount_ = std::min(requestedImageCount_, caps.maxImageCount);
            }
            if (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
                preTransform_ = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
            } else if (caps.currentTransform != 0) {
                preTransform_ = caps.currentTransform;
            }
            if (caps.supportedCompositeAlpha != 0) {
                if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
                    compositeAlpha_ = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
                } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
                    compositeAlpha_ = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
                } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
                    compositeAlpha_ = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
                } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) {
                    compositeAlpha_ = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
                }
            }
        }
        return Result::Success();
    }

    Result CreateOrRecreate() {
        const auto& dp = device_->Dp();
        if (!device_->IsSwapchainExtensionEnabled() || !dp.vkCreateSwapchainKHR ||
            !dp.vkGetSwapchainImagesKHR) {
            return Result::Failure(ErrorCode::Unsupported, "VK_KHR_swapchain not enabled on device");
        }
        Result qr = QuerySurfaceCapabilitiesAndModes();
        if (!qr.ok()) return qr;
        if (extent_.width == 0 || extent_.height == 0) {
            return Result::Success();  // 最小化状态
        }

        VkSwapchainCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        ci.surface = surface_;
        ci.minImageCount = requestedImageCount_;
        ci.imageFormat = ToVkFormat(format_);
        ci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        ci.imageExtent = {extent_.width, extent_.height};
        ci.imageArrayLayers = 1;
        ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | ToVkImageUsage(extraUsage_);
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.preTransform = preTransform_;
        ci.compositeAlpha = compositeAlpha_;
        ci.presentMode = ToVkPresentMode(presentMode_);
        ci.clipped = VK_TRUE;
        ci.oldSwapchain = swapchain_;

        VkSwapchainKHR newSc = VK_NULL_HANDLE;
        VkResult vr = dp.vkCreateSwapchainKHR(device_->GetVkDevice(), &ci, nullptr, &newSc);
        if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateSwapchainKHR");

        DestroySwapChainObjects();
        swapchain_ = newSc;

        uint32_t imgCount = 0;
        dp.vkGetSwapchainImagesKHR(device_->GetVkDevice(), swapchain_, &imgCount, nullptr);
        std::vector<VkImage> vkImages(imgCount);
        dp.vkGetSwapchainImagesKHR(device_->GetVkDevice(), swapchain_, &imgCount, vkImages.data());

        TextureUsage usage = TextureUsage::ColorAttachment | TextureUsage::Present | extraUsage_;
        for (uint32_t i = 0; i < imgCount; ++i) {
            Handle<Texture> th{};
            Handle<TextureView> vh{};
            Result r = device_->RegisterSwapChainImage(vkImages[i], format_, extent_, usage, th, vh);
            if (!r.ok()) return r;
            images_.push_back(th);
            views_.push_back(vh);

            VkSemaphoreCreateInfo sci{};
            sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            VkSemaphore acqSem = VK_NULL_HANDLE;
            VkSemaphore rfSem = VK_NULL_HANDLE;
            dp.vkCreateSemaphore(device_->GetVkDevice(), &sci, nullptr, &acqSem);
            dp.vkCreateSemaphore(device_->GetVkDevice(), &sci, nullptr, &rfSem);
            acquireSems_.push_back(acqSem);
            renderFinishedSems_.push_back(rfSem);
        }
        if (handle_.IsValid()) {
            device_->SetSwapChainRenderFinishedSemaphores(handle_, renderFinishedSems_);
        }
        return Result::Success();
    }

    void RegisterRenderFinishedWithDevice() {
        if (handle_.IsValid()) {
            device_->SetSwapChainRenderFinishedSemaphores(handle_, renderFinishedSems_);
        }
    }

    Result AcquireNextImage(AcquireResult& out, uint64_t timeoutNs) override {
        out = {};
        Result r = device_->CheckUsable();
        if (!r.ok()) return r;
        if ((extent_.width == 0 && extent_.height == 0) || !swapchain_) {
            return Result::Failure(ErrorCode::SwapChainOutOfDate,
                                   "SwapChain minimized or uninitialized");
        }
        VkSemaphore sem = acquireSems_[semCursor_ % acquireSems_.size()];
        uint32_t idx = 0;
        VkResult vr = device_->Dp().vkAcquireNextImageKHR(
            device_->GetVkDevice(), swapchain_, timeoutNs, sem, VK_NULL_HANDLE, &idx);
        if (vr == VK_NOT_READY || vr == VK_TIMEOUT) {
            return Result::Failure(ErrorCode::Timeout,
                                   "vkAcquireNextImageKHR timed out / not ready");
        }
        if (vr != VK_SUCCESS && vr != VK_SUBOPTIMAL_KHR) {
            return VkResultToRhi(vr, "vkAcquireNextImageKHR");
        }
        ++semCursor_;
        out.imageIndex = idx;
        out.imageReady = device_->IssueSwapChainToken(scQueueId_, sem);
        return Result::Success();
    }

    Result Present(Queue& queue, uint32_t imageIndex,
                   const SubmissionToken& renderComplete) override {
        Result r = device_->CheckUsable();
        if (!r.ok()) return r;
        if ((extent_.width == 0 && extent_.height == 0) || !swapchain_) {
            return Result::Failure(ErrorCode::SwapChainOutOfDate, "SwapChain minimized");
        }
        if (!device_->IsIssuedQueueSubmitToken(renderComplete)) {
            return Result::Failure(ErrorCode::InvalidArgument, "Invalid renderComplete token");
        }
        auto* vkq = dynamic_cast<VulkanQueue*>(&queue);
        if (!vkq) return Result::Failure(ErrorCode::InvalidArgument, "Foreign Queue");

        // 优先使用 vkQueueSubmit2 信号的 GPU 二元 renderFinished 信号量，避免帧内 CPU 等待
        VkSemaphore waitSem = device_->ConsumePresentWaitSemaphore(renderComplete);
        if (!waitSem) {
            r = device_->WaitForToken(renderComplete, UINT64_MAX);
            if (!r.ok()) return r;
        }

        VkPresentInfoKHR pi{};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        if (waitSem) {
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &waitSem;
        }
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain_;
        pi.pImageIndices = &imageIndex;
        VkResult vr = device_->Dp().vkQueuePresentKHR(vkq->GetVkQueue(), &pi);
        if (vr == VK_SUBOPTIMAL_KHR) return Result::Success();
        return VkResultToRhi(vr, "vkQueuePresentKHR");
    }

    Result Resize(uint32_t width, uint32_t height) override {
        Result r = device_->CheckUsable();
        if (!r.ok()) return r;
        if ((width == 0) != (height == 0)) return Result::Failure(ErrorCode::InvalidArgument);
        if (width == 0 && height == 0) {
            extent_ = {0, 0};
            return Result::Success();
        }
        (void)device_->Dp().vkDeviceWaitIdle(device_->GetVkDevice());
        extent_ = {width, height};
        return CreateOrRecreate();
    }

    Format GetFormat() const override { return format_; }
    Extent2D GetExtent() const override { return extent_; }
    uint32_t GetImageCount() const override { return static_cast<uint32_t>(images_.size()); }
    Handle<Texture> GetImage(uint32_t index) const override {
        return index < images_.size() ? images_[index] : Handle<Texture>{};
    }
    Handle<TextureView> GetImageView(uint32_t index) const override {
        return index < views_.size() ? views_[index] : Handle<TextureView>{};
    }
    Handle<SwapChain> GetHandle() const override { return handle_; }

    Result SetPresentMode(PresentMode mode) override {
        if (!IsPresentModeSupported(mode)) {
            return Result::Failure(ErrorCode::Unsupported, "PresentMode unsupported by surface (C-52)");
        }
        presentMode_ = mode;
        return Result::Success();
    }
    PresentMode GetPresentMode() const override { return presentMode_; }

private:
    bool IsPresentModeSupported(PresentMode mode) const {
        if (mode == PresentMode::Fifo) return true;
        VkPresentModeKHR target = ToVkPresentMode(mode);
        return std::find(supportedPresentModes_.begin(), supportedPresentModes_.end(), target) !=
               supportedPresentModes_.end();
    }

    void DestroySwapChainObjects() {
        if (handle_.IsValid()) {
            device_->ClearSwapChainRenderFinishedSemaphores(handle_);
        }
        for (size_t i = 0; i < images_.size(); ++i) {
            device_->UnregisterSwapChainImage(images_[i], views_[i]);
        }
        images_.clear();
        views_.clear();
        for (VkSemaphore s : acquireSems_) {
            if (s && device_->GetVkDevice()) {
                device_->Dp().vkDestroySemaphore(device_->GetVkDevice(), s, nullptr);
            }
        }
        acquireSems_.clear();
        for (VkSemaphore s : renderFinishedSems_) {
            if (s && device_->GetVkDevice()) {
                device_->Dp().vkDestroySemaphore(device_->GetVkDevice(), s, nullptr);
            }
        }
        renderFinishedSems_.clear();
        if (swapchain_ && device_->GetVkDevice() && device_->Dp().vkDestroySwapchainKHR) {
            device_->Dp().vkDestroySwapchainKHR(device_->GetVkDevice(), swapchain_, nullptr);
            swapchain_ = VK_NULL_HANDLE;
        }
    }

    VulkanDevice* device_ = nullptr;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    bool ownsSurface_ = false;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    Format format_ = Format::BGRA8Unorm;
    Extent2D extent_{};
    uint32_t requestedImageCount_ = 2;
    PresentMode presentMode_ = PresentMode::Fifo;
    TextureUsage extraUsage_ = TextureUsage::None;
    uint32_t scQueueId_ = 0;
    Handle<SwapChain> handle_{};
    std::vector<VkPresentModeKHR> supportedPresentModes_;
    std::vector<Handle<Texture>> images_;
    std::vector<Handle<TextureView>> views_;
    std::vector<VkSemaphore> acquireSems_;
    std::vector<VkSemaphore> renderFinishedSems_;
    VkSurfaceTransformFlagBitsKHR preTransform_ = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    VkCompositeAlphaFlagBitsKHR compositeAlpha_ = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    uint32_t semCursor_ = 0;
};

Result VulkanDevice::CreateSwapChain(const SwapChainDesc& desc, Handle<SwapChain>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!desc.nativeSurface || desc.width == 0 || desc.height == 0 || desc.imageCount == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid SwapChainDesc");
    }
    auto sc = std::make_unique<VulkanSwapChainImpl>(
        this, reinterpret_cast<VkSurfaceKHR>(desc.nativeSurface), desc);
    r = sc->CreateOrRecreate();
    if (!r.ok()) {
        return r;
    }
    auto* raw = sc.get();
    out = swapChains_.Allocate(id_, std::move(sc));
    raw->SetHandle(out);
    raw->RegisterRenderFinishedWithDevice();
    return Result::Success();
}

}  // namespace rhi::vulkan_backend
