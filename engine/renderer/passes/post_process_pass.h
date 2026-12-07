#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

// 方向一后处理与降噪通道集合：
//   1. ShadowDenoise：3x3 深度感知双边滤波（平滑 4-tap 软阴影半影且保持几何轮廓锐利）
//   2. Mip-Chain Bloom：5 级半分辨率 Karis 亮部提取 + 降采样 + 3x3 Tent 累加升采样
//   3. TAA Resolve：深度重投影 + 3x3 邻域 AABB 色彩钳位 + 乒乓历史帧累积抗锯齿
class PostProcessPass {
public:
    static constexpr uint32_t kMaxBloomMips = 5;

    PostProcessPass() = default;
    ~PostProcessPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsShadowDenoiseSupported() const noexcept { return shadowDenoiseSupported_; }
    bool IsBloomSupported() const noexcept { return bloomSupported_; }
    bool IsTaaSupported() const noexcept { return taaSupported_; }
    bool IsAutoExposureSupported() const noexcept { return autoExposureSupported_; }

    // 确保指定分辨率的 Bloom 金字塔与 TAA 双份乒乓历史纹理就绪；分辨率变更时自动重建
    [[nodiscard]] rhi::Result EnsureTargets(uint32_t width, uint32_t height, bool needBloom,
                                            bool needTaa, bool& outResized);

    // 录制 3x3 深度感知双边阴影降噪
    [[nodiscard]] rhi::Result RecordShadowDenoise(rhi::CommandList& cmd,
                                                  rhi::DescriptorCache& descriptorCache,
                                                  rhi::Handle<rhi::TextureView> rawShadowView,
                                                  rhi::Handle<rhi::TextureView> depthView,
                                                  rhi::Handle<rhi::TextureView> outDenoisedView,
                                                  uint32_t width, uint32_t height) const;

    // 录制 5 级 Mip-Chain Bloom（要求 bloomTex_ 全部 mip 处于 StorageReadWrite/GENERAL）
    [[nodiscard]] rhi::Result RecordBloom(rhi::CommandList& cmd,
                                          rhi::DescriptorCache& descriptorCache,
                                          rhi::Handle<rhi::TextureView> hdrInputView,
                                          uint32_t srcWidth, uint32_t srcHeight, float threshold,
                                          float knee = 0.5f) const;

    // 录制 TAA 时域解析（支持 M14 逐像素动态运动矢量补偿与 Velocity 调试视图）
    [[nodiscard]] rhi::Result RecordTaaResolve(rhi::CommandList& cmd,
                                               rhi::DescriptorCache& descriptorCache,
                                               rhi::Handle<rhi::Buffer> cameraUbo,
                                               rhi::Handle<rhi::TextureView> currHdrView,
                                               rhi::Handle<rhi::TextureView> depthView,
                                               uint32_t prevHistoryIdx, uint32_t currHistoryIdx,
                                               bool historyValid, float blendAlpha = 0.14f,
                                               rhi::Handle<rhi::TextureView> velocityView = {},
                                               bool debugVelocityOnly = false) const;

    rhi::Handle<rhi::Texture> GetBloomTexture() const noexcept { return bloomTex_; }
    rhi::Handle<rhi::TextureView> GetBloomSampledView() const noexcept { return bloomMip0View_; }
    uint32_t GetBloomMipCount() const noexcept { return bloomMipCount_; }

    rhi::Handle<rhi::Texture> GetTaaHistoryTexture(uint32_t idx) const noexcept {
        return taaHistory_[idx & 1u].texture;
    }
    rhi::Handle<rhi::TextureView> GetTaaHistoryView(uint32_t idx) const noexcept {
        return taaHistory_[idx & 1u].view;
    }
    bool IsTaaHistoryInitialized(uint32_t idx) const noexcept {
        return taaHistory_[idx & 1u].initializedOnce;
    }
    void MarkTaaHistoryInitialized(uint32_t idx) noexcept {
        taaHistory_[idx & 1u].initializedOnce = true;
    }

    // 录制 Compute 自动曝光（256-bin Log2 亮度直方图 + 百分位裁剪 + 时域人眼适应）
    [[nodiscard]] rhi::Result RecordAutoExposure(rhi::CommandList& cmd,
                                                 rhi::DescriptorCache& descriptorCache,
                                                 rhi::Handle<rhi::TextureView> hdrInputView,
                                                 uint32_t width, uint32_t height, float dtSeconds,
                                                 float keyValue, float minExposure,
                                                 float maxExposure, float adaptSpeed,
                                                 bool resetAdaptation) const;

    rhi::Handle<rhi::Buffer> GetExposureBuffer() const noexcept { return exposureBuf_; }
    rhi::Handle<rhi::Buffer> GetHistogramBuffer() const noexcept { return histogramBuf_; }
    rhi::Handle<rhi::Buffer> GetFallbackExposureBuffer() const noexcept {
        return fallbackExposureBuf_;
    }

    // 1x1 恒定纯黑纹理，供 Bloom 禁用时绑定至 PostProcessToneMap Set 0 Binding 2
    rhi::Handle<rhi::Texture> GetFallbackBlackTexture() const noexcept { return fallbackBlackTex_; }
    rhi::Handle<rhi::TextureView> GetFallbackBlackView() const noexcept {
        return fallbackBlackView_;
    }

private:
    struct TaaSlot {
        rhi::Handle<rhi::Texture> texture{};
        rhi::Handle<rhi::TextureView> view{};
        bool initializedOnce = false;
    };

    void DestroyBloomTargets();
    void DestroyTaaTargets();

    rhi::Device* device_ = nullptr;
    bool shadowDenoiseSupported_ = false;
    bool bloomSupported_ = false;
    bool taaSupported_ = false;
    bool autoExposureSupported_ = false;

    uint32_t bloomBaseW_ = 0;
    uint32_t bloomBaseH_ = 0;
    uint32_t bloomMipCount_ = 1;
    uint32_t taaW_ = 0;
    uint32_t taaH_ = 0;

    rhi::Handle<rhi::Sampler> clampLinearSampler_{};
    rhi::Handle<rhi::Texture> fallbackBlackTex_{};
    rhi::Handle<rhi::TextureView> fallbackBlackView_{};
    rhi::Handle<rhi::Buffer> fallbackExposureBuf_{};
    rhi::Handle<rhi::Buffer> histogramBuf_{};
    rhi::Handle<rhi::Buffer> exposureBuf_{};

    // Auto-Exposure
    rhi::Handle<rhi::Shader> aeHistCs_{};
    rhi::Handle<rhi::Shader> aeAdaptCs_{};
    rhi::Handle<rhi::BindingLayout> aeHistBL_{};
    rhi::Handle<rhi::BindingLayout> aeAdaptBL_{};
    rhi::Handle<rhi::PipelineLayout> aeHistPL_{};
    rhi::Handle<rhi::PipelineLayout> aeAdaptPL_{};
    rhi::Handle<rhi::Pipeline> aeHistPipeline_{};
    rhi::Handle<rhi::Pipeline> aeAdaptPipeline_{};

    // Shadow Denoise
    rhi::Handle<rhi::Shader> shadowDenoiseCs_{};
    rhi::Handle<rhi::BindingLayout> shadowDenoiseBL_{};
    rhi::Handle<rhi::PipelineLayout> shadowDenoisePL_{};
    rhi::Handle<rhi::Pipeline> shadowDenoisePipeline_{};

    // Bloom Mip-Chain
    rhi::Handle<rhi::Shader> bloomDownCs_{};
    rhi::Handle<rhi::Shader> bloomUpCs_{};
    rhi::Handle<rhi::BindingLayout> bloomDownBL_{};
    rhi::Handle<rhi::BindingLayout> bloomUpBL_{};
    rhi::Handle<rhi::PipelineLayout> bloomDownPL_{};
    rhi::Handle<rhi::PipelineLayout> bloomUpPL_{};
    rhi::Handle<rhi::Pipeline> bloomDownPipeline_{};
    rhi::Handle<rhi::Pipeline> bloomUpPipeline_{};
    rhi::Handle<rhi::Texture> bloomTex_{};
    rhi::Handle<rhi::TextureView> bloomMip0View_{};
    std::vector<rhi::Handle<rhi::TextureView>> bloomMipViews_;

    // TAA Resolve
    rhi::Handle<rhi::Shader> taaCs_{};
    rhi::Handle<rhi::BindingLayout> taaBL_{};
    rhi::Handle<rhi::PipelineLayout> taaPL_{};
    rhi::Handle<rhi::Pipeline> taaPipeline_{};
    std::array<TaaSlot, 2> taaHistory_{};
};

}  // namespace renderer::passes
