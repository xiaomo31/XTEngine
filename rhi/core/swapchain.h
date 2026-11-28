#pragma once

#include "rhi/core/types.h"

namespace rhi {

struct AcquireResult {
    uint32_t imageIndex = 0;
    SubmissionToken imageReady{};
};

enum class PresentMode : uint32_t { Fifo, Mailbox, Immediate };

class SwapChain {
public:
    virtual ~SwapChain() = default;

    [[nodiscard]] virtual Result AcquireNextImage(AcquireResult& out, uint64_t timeoutNs = 0) = 0;
    [[nodiscard]] virtual Result Present(Queue& queue, uint32_t imageIndex,
                                         const SubmissionToken& renderComplete) = 0;
    [[nodiscard]] virtual Result Resize(uint32_t width, uint32_t height) = 0;

    virtual Format GetFormat() const = 0;
    virtual Extent2D GetExtent() const = 0;
    virtual uint32_t GetImageCount() const = 0;
    virtual Handle<Texture> GetImage(uint32_t index) const = 0;
    virtual Handle<TextureView> GetImageView(uint32_t index) const = 0;
    virtual Handle<SwapChain> GetHandle() const = 0;

    [[nodiscard]] virtual Result SetPresentMode(PresentMode) = 0;
    virtual PresentMode GetPresentMode() const = 0;
};

}  // namespace rhi
