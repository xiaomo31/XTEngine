#pragma once

#include <array>
#include <cstdint>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct alignas(16) VolumetricFogUniformBlock {
    uint32_t gridDimsAndFlags[4] = {96u, 54u, 48u, 0u};  // w: bit0=historyValid, bit1=useCsm, bit2=useClusterLights
    float depthParams[4] = {0.5f, 42.0f, 4.4308168f, 0.0f};  // x=near, y=far, z=log(far/near), w=frameIndex
    float fogParams[4] = {0.022f, 0.22f, 0.0f, 0.62f};       // x=density, y=heightFalloff, z=baseHeight, w=anisotropyG
    float sunColorAndIntensity[4] = {1.0f, 0.86f, 0.66f, 2.8f};
    float ambientColorAndStrength[4] = {0.42f, 0.56f, 0.78f, 0.32f};
    float camForwardAndLightCount[4] = {0.0f, 0.0f, -1.0f, 0.0f};
    float prevCamPosAndBlend[4] = {0.0f, 0.0f, 0.0f, 0.78f};
    float prevCamForwardAndPad[4] = {0.0f, 0.0f, -1.0f, 0.0f};
};
static_assert(sizeof(VolumetricFogUniformBlock) == 128,
              "VolumetricFogUniformBlock must match GLSL std140");

// M14：Froxel 3D 体积雾与实时光束（God Rays）通道
//   Pass 1 (VolumetricInjectPass): 注入方向光（Henyey-Greenstein 相位 + RayQuery TLAS 或 3 级 CSM 实时阴影）
//                                  + 高度指数密度 + Clustered Forward+ 彩色聚光/点光 + 3D 时域重投影
//   Pass 2 (VolumetricIntegratePass): 沿深度切片前向 Beer-Lambert 能量守恒散射与透射率积分
//   Pass 3 (VolumetricApplyPass): 三线性采样 3D 体积查找表并合成到 HDR 帧缓冲（支持 VOLUMETRIC 调试视图）
class VolumetricFogPass {
public:
    static constexpr uint32_t kGridX = 96;
    static constexpr uint32_t kGridY = 54;
    static constexpr uint32_t kGridZ = 48;

    VolumetricFogPass() = default;
    ~VolumetricFogPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool IsRayQueryInjectSupported() const noexcept { return rtInjectSupported_; }

    rhi::Handle<rhi::Texture> GetScatterVolume(uint32_t slot) const noexcept {
        return scatterVol_[slot & 1u].texture;
    }
    rhi::Handle<rhi::TextureView> GetScatterVolumeView(uint32_t slot) const noexcept {
        return scatterVol_[slot & 1u].view;
    }
    bool IsScatterSlotInitialized(uint32_t slot) const noexcept {
        return scatterVol_[slot & 1u].initializedOnce;
    }
    void MarkScatterSlotInitialized(uint32_t slot) noexcept {
        scatterVol_[slot & 1u].initializedOnce = true;
    }
    void ResetTemporalHistory() noexcept {
        scatterVol_[0].initializedOnce = false;
        scatterVol_[1].initializedOnce = false;
    }

    rhi::Handle<rhi::Texture> GetIntegratedVolume() const noexcept { return integratedVol_; }
    rhi::Handle<rhi::TextureView> GetIntegratedVolumeView() const noexcept {
        return integratedVolView_;
    }
    rhi::Handle<rhi::Buffer> GetFallbackCsmUbo() const noexcept { return fallbackCsmUbo_; }
    rhi::Handle<rhi::Buffer> GetFallbackLightBuffer() const noexcept { return fallbackLightBuf_; }
    rhi::Handle<rhi::Texture> GetFallbackDepth2D() const noexcept { return fallbackDepth2D_; }
    rhi::Handle<rhi::TextureView> GetFallbackDepth2DView() const noexcept {
        return fallbackDepth2DView_;
    }

    [[nodiscard]] rhi::Result RecordInject(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> fogUbo,
        rhi::Handle<rhi::Buffer> csmUbo, rhi::Handle<rhi::Buffer> clusterLightBuf,
        uint32_t prevSlot, uint32_t currSlot, bool historyValid,
        const std::array<rhi::Handle<rhi::TextureView>, 3>& csmCascadeViews,
        rhi::Handle<rhi::AccelerationStructure> sceneTlas, bool useRayQuery,
        rhi::Handle<rhi::TextureView> localShadowAtlasView = {},
        rhi::Handle<rhi::Buffer> localShadowUbo = {}) const;

    [[nodiscard]] rhi::Result RecordIntegrate(rhi::CommandList& cmd,
                                              rhi::DescriptorCache& descriptorCache,
                                              rhi::Handle<rhi::Buffer> cameraUbo,
                                              rhi::Handle<rhi::Buffer> fogUbo,
                                              uint32_t currSlot) const;

    [[nodiscard]] rhi::Result RecordApply(rhi::CommandList& cmd,
                                          rhi::DescriptorCache& descriptorCache,
                                          rhi::Handle<rhi::Buffer> cameraUbo,
                                          rhi::Handle<rhi::Buffer> fogUbo,
                                          rhi::Handle<rhi::TextureView> litHdrView,
                                          rhi::Handle<rhi::TextureView> depthView,
                                          rhi::Handle<rhi::TextureView> outHdrView, uint32_t width,
                                          uint32_t height, float strength,
                                          bool debugVolumetricOnly) const;

private:
    struct VolumeSlot {
        rhi::Handle<rhi::Texture> texture{};
        rhi::Handle<rhi::TextureView> view{};
        bool initializedOnce = false;
    };

    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool rtInjectSupported_ = false;

    std::array<VolumeSlot, 2> scatterVol_{};
    rhi::Handle<rhi::Texture> integratedVol_{};
    rhi::Handle<rhi::TextureView> integratedVolView_{};

    rhi::Handle<rhi::Sampler> linearClampSampler_{};
    rhi::Handle<rhi::Buffer> fallbackCsmUbo_{};
    rhi::Handle<rhi::Buffer> fallbackLightBuf_{};
    rhi::Handle<rhi::Texture> fallbackDepth2D_{};
    rhi::Handle<rhi::TextureView> fallbackDepth2DView_{};

    rhi::Handle<rhi::Shader> injectCsmCs_{};
    rhi::Handle<rhi::BindingLayout> injectCsmBL_{};
    rhi::Handle<rhi::PipelineLayout> injectCsmPL_{};
    rhi::Handle<rhi::Pipeline> injectCsmPipeline_{};

    rhi::Handle<rhi::Shader> injectRtCs_{};
    rhi::Handle<rhi::BindingLayout> injectRtBL_{};
    rhi::Handle<rhi::PipelineLayout> injectRtPL_{};
    rhi::Handle<rhi::Pipeline> injectRtPipeline_{};

    rhi::Handle<rhi::Shader> integrateCs_{};
    rhi::Handle<rhi::BindingLayout> integrateBL_{};
    rhi::Handle<rhi::PipelineLayout> integratePL_{};
    rhi::Handle<rhi::Pipeline> integratePipeline_{};

    rhi::Handle<rhi::Shader> applyCs_{};
    rhi::Handle<rhi::BindingLayout> applyBL_{};
    rhi::Handle<rhi::PipelineLayout> applyPL_{};
    rhi::Handle<rhi::Pipeline> applyPipeline_{};
};

}  // namespace renderer::passes
