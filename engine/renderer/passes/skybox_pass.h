#pragma once

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

// 程序化大气 / Compute SkyEnv 天空盒渲染通道：
// - 在 OpaqueScenePass 之后、TransparentPass 之前执行；
// - 全屏三角形定位在远平面 z=1.0 并配合只读深度测试（depthCompare=LessEqual, depthWrite=false），
//   仅着色背景空洞像素（硬件 Early-Z 零过绘）；
// - 优先采样 IblBaker 启动期烘焙的等距柱状 HDR SkyEnv 贴图，在无 Compute 能力时自动无缝回退至着色器解析天空。
class SkyboxPass {
public:
    SkyboxPass() = default;
    ~SkyboxPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device, rhi::Format hdrFormat,
                                         rhi::Format depthFormat);
    void Shutdown();

    bool IsInitialized() const noexcept { return pipeline_.IsValid(); }

    // 在活跃 RenderPass（HDR Color Load + ReadOnly Depth Load）内录制天空盒全屏三角形
    // skyMode: 0=解析天空, 1=等距柱状 SkyEnv HDR, 2=M22 Hillaire SkyView LUT
    [[nodiscard]] rhi::Result Record(rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
                                     rhi::Handle<rhi::Buffer> cameraUbo,
                                     rhi::Handle<rhi::TextureView> skyEnvView,
                                     rhi::Handle<rhi::Sampler> skySampler, bool useEnvTex,
                                     float exposure = 1.0f, float sunIntensity = 2.6f,
                                     bool useAtmosphereLut = false,
                                     rhi::Handle<rhi::TextureView> transmittanceView = {},
                                     rhi::Handle<rhi::TextureView> volCloudsView = {},
                                     float cloudBlend = 0.0f) const;

private:
    rhi::Device* device_ = nullptr;
    rhi::Handle<rhi::Shader> vs_{};
    rhi::Handle<rhi::Shader> fs_{};
    rhi::Handle<rhi::BindingLayout> bl_{};
    rhi::Handle<rhi::PipelineLayout> pl_{};
    rhi::Handle<rhi::Pipeline> pipeline_{};
};

}  // namespace renderer::passes
