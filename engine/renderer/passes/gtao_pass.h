#pragma once

#include <cstdint>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

// M10：屏幕空间地平线环境光遮蔽（GTAO）+ 深度感知 3x3 双边模糊与 ShadowAO 合成通道
// 1. GtaoPass：从深度缓冲重建世界位置与稳健法线，沿 4 方向 × 4 步长积分地平线遮蔽因子
// 2. GtaoBlurCompositePass：3x3 深度感知双边模糊消除噪点，并与基线 ShadowAO 合并输出至最终 ShadowAO 纹理
class GtaoPass {
public:
    GtaoPass() = default;
    ~GtaoPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    // 录制原始 GTAO Compute 通道
    [[nodiscard]] rhi::Result RecordGtao(rhi::CommandList& cmd,
                                         rhi::DescriptorCache& descriptorCache,
                                         rhi::Handle<rhi::Buffer> cameraUbo,
                                         rhi::Handle<rhi::TextureView> depthView,
                                         rhi::Handle<rhi::TextureView> outRawGtaoView,
                                         uint32_t width, uint32_t height, float radiusWorld = 1.35f,
                                         float intensity = 1.35f, float bias = 0.04f) const;

    // 录制 3x3 深度感知双边模糊并与基线 ShadowAO（RayQuery 阴影/AO 或 1x1 白色回退）合成
    [[nodiscard]] rhi::Result RecordBlurAndComposite(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::TextureView> rawGtaoView, rhi::Handle<rhi::TextureView> baseShadowAoView,
        rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> outCombinedView,
        uint32_t width, uint32_t height, float gtaoStrength, bool baseShadowValid) const;

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;

    rhi::Handle<rhi::Sampler> clampSampler_{};

    rhi::Handle<rhi::Shader> gtaoCs_{};
    rhi::Handle<rhi::BindingLayout> gtaoBL_{};
    rhi::Handle<rhi::PipelineLayout> gtaoPL_{};
    rhi::Handle<rhi::Pipeline> gtaoPipeline_{};

    rhi::Handle<rhi::Shader> blurCs_{};
    rhi::Handle<rhi::BindingLayout> blurBL_{};
    rhi::Handle<rhi::PipelineLayout> blurPL_{};
    rhi::Handle<rhi::Pipeline> blurPipeline_{};
};

}  // namespace renderer::passes
