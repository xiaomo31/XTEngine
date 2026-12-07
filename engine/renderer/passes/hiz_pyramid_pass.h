#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

// 方向二：保守最大深度 Hi-Z 金字塔构建通道（支持乒乓双金字塔供两阶段遮挡剔除使用）
// 全部 mip 均在 StorageReadWrite (VK_IMAGE_LAYOUT_GENERAL) 内完成逐级降采样，
// 结束后由 RenderGraph 统一转换全部 mip 至 ShaderRead 供 Compute Culler 与 Meshlet Task 采样。
class HiZPyramidPass {
public:
    static constexpr uint32_t kMaxMipLevels = 8;

    HiZPyramidPass() = default;
    ~HiZPyramidPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    // 确保指定分辨率的双份乒乓 Hi-Z 金字塔就绪；分辨率变更时自动重建并重置历史有效位
    [[nodiscard]] rhi::Result EnsurePyramids(uint32_t width, uint32_t height,
                                             bool& outResized);

    // 录制单次 Hi-Z 金字塔构建（要求目标金字塔处于 StorageReadWrite，depthView 处于 ShaderRead）
    [[nodiscard]] rhi::Result RecordBuild(rhi::CommandList& cmd,
                                          rhi::DescriptorCache& descriptorCache,
                                          rhi::Handle<rhi::TextureView> depthView,
                                          uint32_t pyramidIndex) const;

    rhi::Handle<rhi::Texture> GetPyramidTexture(uint32_t index) const noexcept {
        return pyramids_[index & 1u].texture;
    }
    rhi::Handle<rhi::TextureView> GetPyramidSampledView(uint32_t index) const noexcept {
        return pyramids_[index & 1u].fullSampledView;
    }
    bool IsPyramidInitialized(uint32_t index) const noexcept {
        return pyramids_[index & 1u].initializedOnce;
    }
    void MarkPyramidInitialized(uint32_t index) noexcept {
        pyramids_[index & 1u].initializedOnce = true;
    }

    uint32_t GetWidth() const noexcept { return width_; }
    uint32_t GetHeight() const noexcept { return height_; }
    uint32_t GetMipCount() const noexcept { return mipCount_; }

    // 1x1 恒定 1.0f 的默认回退 Hi-Z 纹理（Hi-Z 禁用或首帧无历史深度时绑定，永不遮挡剔除）
    rhi::Handle<rhi::Texture> GetFallbackTexture() const noexcept { return fallbackTex_; }
    rhi::Handle<rhi::TextureView> GetFallbackView() const noexcept { return fallbackView_; }
    rhi::Handle<rhi::Sampler> GetClampSampler() const noexcept { return clampSampler_; }

private:
    struct PyramidSlot {
        rhi::Handle<rhi::Texture> texture{};
        rhi::Handle<rhi::TextureView> fullSampledView{};
        std::vector<rhi::Handle<rhi::TextureView>> mipViews;
        bool initializedOnce = false;
    };

    void DestroyPyramids();

    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t mipCount_ = 1;

    rhi::Handle<rhi::Shader> cs_{};
    rhi::Handle<rhi::BindingLayout> bl_{};
    rhi::Handle<rhi::PipelineLayout> pl_{};
    rhi::Handle<rhi::Pipeline> pipeline_{};
    rhi::Handle<rhi::Sampler> clampSampler_{};

    rhi::Handle<rhi::Texture> fallbackTex_{};
    rhi::Handle<rhi::TextureView> fallbackView_{};

    std::array<PyramidSlot, 2> pyramids_{};
};

}  // namespace renderer::passes
