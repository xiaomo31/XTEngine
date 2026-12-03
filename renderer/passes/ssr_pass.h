#pragma once

#include <cstdint>

#include "rhi/core/rhi.h"

namespace renderer::passes {

// M12：Hi-Z 层级加速屏幕空间反射（SSR）+ 粗糙度感知 3×3 双边合成通道
//   1. RecordTrace：消费 Opaque+Skybox HDR、全分辨率 Depth、Hi-Z 金字塔与 Surface MRT（OctNormal+Roughness+Metallic），
//      执行 Hi-Z 跳步 + 4 步二分精炼，输出 RGBA16Float（rgb=命中 HDR 反射色，a=置信度）。
//   2. RecordComposite：执行粗糙度驱动的 3×3 深度敏感双边滤波，按 Fresnel 权重与原 HDR 场景无缝融合
//      （并支持 DebugViewMode::Ssr 独立反射诊断视图）。
class SsrPass {
public:
    SsrPass() = default;
    ~SsrPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    [[nodiscard]] rhi::Result RecordTrace(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::TextureView> hdrSceneView,
        rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> hizView,
        rhi::Handle<rhi::TextureView> surfaceView, rhi::Handle<rhi::TextureView> outSsrRawView,
        uint32_t width, uint32_t height, float maxDistance = 24.0f, float maxRoughness = 0.65f,
        float thickness = 0.45f, uint32_t hizMaxMip = 0u) const;

    [[nodiscard]] rhi::Result RecordComposite(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::TextureView> hdrSceneView,
        rhi::Handle<rhi::TextureView> ssrRawView, rhi::Handle<rhi::TextureView> surfaceView,
        rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> outHdrSsrView,
        uint32_t width, uint32_t height, float ssrIntensity = 0.85f,
        bool debugSsrOnly = false) const;

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;

    rhi::Handle<rhi::Sampler> linearSampler_{};
    rhi::Handle<rhi::Sampler> pointSampler_{};

    rhi::Handle<rhi::Shader> traceCs_{};
    rhi::Handle<rhi::BindingLayout> traceBL_{};
    rhi::Handle<rhi::PipelineLayout> tracePL_{};
    rhi::Handle<rhi::Pipeline> tracePipeline_{};

    rhi::Handle<rhi::Shader> compCs_{};
    rhi::Handle<rhi::BindingLayout> compBL_{};
    rhi::Handle<rhi::PipelineLayout> compPL_{};
    rhi::Handle<rhi::Pipeline> compPipeline_{};
};

}  // namespace renderer::passes
