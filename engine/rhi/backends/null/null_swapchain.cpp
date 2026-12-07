#include "engine/rhi/backends/null/null_internal.h"
#include "engine/rhi/backends/null/null_backend.h"

#include <optional>
#include <vector>

namespace rhi::null_backend {

class NullSwapChainImpl : public SwapChain {
public:
    NullSwapChainImpl(NullDevice* device, const SwapChainDesc& desc)
        : device_(device),
          format_(desc.format == Format::Undefined ? Format::RGBA8Unorm : desc.format),
          extent_{desc.width, desc.height},
          imageCount_(desc.imageCount),
          presentMode_(desc.presentMode),
          extraUsage_(desc.extraUsage),
          scQueueId_(device->AllocateSwapChainQueueId()) {
        AllocateImages();
    }

    ~NullSwapChainImpl() override { ReleaseImages(); }

    void SetHandle(Handle<SwapChain> h) { handle_ = h; }
    void SetInjectOutOfDate(bool v) { outOfDate_ = v; }
    void SetPresentModeSupport(bool allowMailbox, bool allowImmediate) {
        allowMailbox_ = allowMailbox;
        allowImmediate_ = allowImmediate;
    }

    Result AcquireNextImage(AcquireResult& out, uint64_t /*timeoutNs*/) override {
        out = {};
        Result r = device_->CheckUsable();
        if (!r.ok()) return r;
        if (outOfDate_ || (extent_.width == 0 && extent_.height == 0)) {
            return Result::Failure(ErrorCode::SwapChainOutOfDate,
                                   "SwapChain out of date or minimized");
        }
        if (acquiredIndex_.has_value()) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "Previous acquired image not yet Presented");
        }
        uint32_t idx = nextImageIndex_;
        nextImageIndex_ = (nextImageIndex_ + 1) % imageCount_;
        acquiredIndex_ = idx;
        out.imageIndex = idx;
        out.imageReady = device_->IssueSwapChainImageReadyToken(scQueueId_);
        return Result::Success();
    }

    Result Present(Queue& queue, uint32_t imageIndex,
                   const SubmissionToken& renderComplete) override {
        Result r = device_->CheckUsable();
        if (!r.ok()) return r;
        if (outOfDate_ || (extent_.width == 0 && extent_.height == 0)) {
            return Result::Failure(ErrorCode::SwapChainOutOfDate,
                                   "SwapChain out of date or minimized");
        }
        if (queue.GetQueueType() != QueueType::Graphics) {
            return Result::Failure(ErrorCode::Unsupported, "Present only allowed on Graphics queue");
        }
        if (!device_->IsIssuedQueueSubmitToken(renderComplete)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Present requires a valid queue SubmissionToken (Q-98)");
        }
        if (!acquiredIndex_.has_value() || *acquiredIndex_ != imageIndex) {
            return Result::Failure(ErrorCode::InvalidState, "Image was not acquired");
        }
        acquiredIndex_.reset();
        return Result::Success();
    }

    Result Resize(uint32_t width, uint32_t height) override {
        Result r = device_->CheckUsable();
        if (!r.ok()) return r;
        if (acquiredIndex_.has_value()) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "Cannot Resize SwapChain while an image is acquired");
        }
        if ((width == 0) != (height == 0)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Resize forbids single-dimension zero");
        }
        if (width == 0 && height == 0) {
            // 最小化：不重建底层，GetExtent 返回 {0,0}（Q-129）
            extent_ = {0, 0};
            return Result::Success();
        }
        ReleaseImages();
        extent_ = {width, height};
        outOfDate_ = false;
        AllocateImages();
        return Result::Success();
    }

    Format GetFormat() const override { return format_; }
    Extent2D GetExtent() const override { return extent_; }
    uint32_t GetImageCount() const override { return imageCount_; }
    Handle<Texture> GetImage(uint32_t index) const override {
        return (index < images_.size()) ? images_[index] : Handle<Texture>{};
    }
    Handle<TextureView> GetImageView(uint32_t index) const override {
        return (index < views_.size()) ? views_[index] : Handle<TextureView>{};
    }
    Handle<SwapChain> GetHandle() const override { return handle_; }

    Result SetPresentMode(PresentMode mode) override {
        if (acquiredIndex_.has_value()) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "SetPresentMode must be called before AcquireNextImage");
        }
        if (mode == PresentMode::Mailbox && !allowMailbox_) {
            return Result::Failure(ErrorCode::Unsupported, "PresentMode::Mailbox unsupported");
        }
        if (mode == PresentMode::Immediate && !allowImmediate_) {
            return Result::Failure(ErrorCode::Unsupported, "PresentMode::Immediate unsupported");
        }
        presentMode_ = mode;
        return Result::Success();
    }

    PresentMode GetPresentMode() const override { return presentMode_; }

private:
    void AllocateImages() {
        images_.clear();
        views_.clear();
        if (extent_.width == 0 || extent_.height == 0) return;
        TextureDesc td{};
        td.type = TextureType::Texture2D;
        td.format = format_;
        td.extent = {extent_.width, extent_.height, 1};
        td.usage = TextureUsage::ColorAttachment | TextureUsage::Present | extraUsage_;
        for (uint32_t i = 0; i < imageCount_; ++i) {
            Handle<Texture> th{};
            Handle<TextureView> vh{};
            if (device_->CreateManagedSwapChainImage(td, th, vh).ok()) {
                images_.push_back(th);
                views_.push_back(vh);
            }
        }
    }

    void ReleaseImages() {
        for (size_t i = 0; i < images_.size(); ++i) {
            device_->ReleaseManagedSwapChainImage(images_[i], views_[i]);
        }
        images_.clear();
        views_.clear();
    }

    NullDevice* device_ = nullptr;
    Format format_ = Format::RGBA8Unorm;
    Extent2D extent_{};
    uint32_t imageCount_ = 2;
    PresentMode presentMode_ = PresentMode::Fifo;
    bool allowMailbox_ = false;
    bool allowImmediate_ = true;
    TextureUsage extraUsage_ = TextureUsage::None;
    uint32_t scQueueId_ = 0;
    Handle<SwapChain> handle_{};
    std::vector<Handle<Texture>> images_;
    std::vector<Handle<TextureView>> views_;
    uint32_t nextImageIndex_ = 0;
    std::optional<uint32_t> acquiredIndex_;
    bool outOfDate_ = false;
};

Result NullDevice::CreateSwapChain(const SwapChainDesc& desc, Handle<SwapChain>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (desc.width == 0 || desc.height == 0 || desc.imageCount == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid SwapChain dimensions/imageCount");
    }
    auto sc = std::make_unique<NullSwapChainImpl>(this, desc);
    auto* raw = sc.get();
    out = swapChains_.Allocate(id_, std::move(sc));
    raw->SetHandle(out);
    return Result::Success();
}

void InjectSwapChainOutOfDate(SwapChain& swapChain, bool outOfDate) {
    if (auto* impl = dynamic_cast<NullSwapChainImpl*>(&swapChain)) {
        impl->SetInjectOutOfDate(outOfDate);
    }
}

void SetNullSwapChainPresentModeSupport(SwapChain& swapChain, bool allowMailbox,
                                        bool allowImmediate) {
    if (auto* impl = dynamic_cast<NullSwapChainImpl*>(&swapChain)) {
        impl->SetPresentModeSupport(allowMailbox, allowImmediate);
    }
}

}  // namespace rhi::null_backend
