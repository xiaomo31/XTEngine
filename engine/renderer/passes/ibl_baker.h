#pragma once

#include <cstdint>
#include <vector>

#include "engine/renderer/assets/hdr_loader.h"
#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

// 方向一：Compute IBL 预计算烘焙器
// 在 SceneRenderer::Initialize() 的初始化命令列表内一次性于 GPU 上完成：
//   1. 程序化物理大气天空盒等距柱状投影环境贴图 (SkyEnv)
//   2. 余弦加权漫反射辐照度图 (Diffuse Irradiance)
//   3. 5 级粗糙度 GGX 重要性采样镜面预滤波环境图 (Specular Prefiltered)
//   4. Split-Sum GGX BRDF 积分查找表 (BRDF LUT)
// 零逐帧开销；烘培完成后全部转换至 ShaderRead 供 Bindless PBR 片元着色器采样。
class IblBaker {
public:
    static constexpr uint32_t kPrefilterMipLevels = 5;

    IblBaker() = default;
    ~IblBaker();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device,
                                         const assets::LoadedHdrImage* externalHdr = nullptr);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool UsesExternalHdr() const noexcept { return usesExternalHdr_; }

    // 在初始化期 CommandList（手动屏障模式）中录制一次性 IBL 烘焙并转换至 ShaderRead
    // 若 Initialize 传入了外部 .hdr 环境贴图，则直接以 Flush 上传该贴图替代程序化天空生成
    [[nodiscard]] rhi::Result RecordBake(rhi::CommandList& cmd,
                                         rhi::DescriptorCache& descriptorCache,
                                         const float sunDir[3], float sunIntensity = 2.6f);

    rhi::Handle<rhi::TextureView> GetSkyEnvView() const noexcept { return skyEnvView_; }
    rhi::Handle<rhi::Sampler> GetEnvSampler() const noexcept { return envSampler_; }
    rhi::Handle<rhi::TextureView> GetIrradianceView() const noexcept { return irradianceView_; }
    rhi::Handle<rhi::TextureView> GetPrefilterView() const noexcept { return prefilterFullView_; }
    rhi::Handle<rhi::TextureView> GetBrdfLutView() const noexcept { return brdfLutView_; }

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool usesExternalHdr_ = false;
    uint32_t skyW_ = 512;
    uint32_t skyH_ = 256;
    std::vector<uint16_t> pendingHdrHalfPixels_;

    rhi::Handle<rhi::Sampler> envSampler_{};

    rhi::Handle<rhi::Texture> skyEnvTex_{};
    rhi::Handle<rhi::TextureView> skyEnvView_{};
    rhi::Handle<rhi::Texture> irradianceTex_{};
    rhi::Handle<rhi::TextureView> irradianceView_{};
    rhi::Handle<rhi::Texture> prefilterTex_{};
    rhi::Handle<rhi::TextureView> prefilterFullView_{};
    std::vector<rhi::Handle<rhi::TextureView>> prefilterMipViews_;
    rhi::Handle<rhi::Texture> brdfLutTex_{};
    rhi::Handle<rhi::TextureView> brdfLutView_{};

    rhi::Handle<rhi::Shader> skyCs_{};
    rhi::Handle<rhi::Shader> irrCs_{};
    rhi::Handle<rhi::Shader> prefilterCs_{};
    rhi::Handle<rhi::Shader> brdfCs_{};

    rhi::Handle<rhi::BindingLayout> writeOnly1BL_{};
    rhi::Handle<rhi::BindingLayout> sampleWriteBL_{};

    rhi::Handle<rhi::PipelineLayout> skyPL_{};
    rhi::Handle<rhi::PipelineLayout> irrPL_{};
    rhi::Handle<rhi::PipelineLayout> prefilterPL_{};
    rhi::Handle<rhi::PipelineLayout> brdfPL_{};

    rhi::Handle<rhi::Pipeline> skyPipeline_{};
    rhi::Handle<rhi::Pipeline> irrPipeline_{};
    rhi::Handle<rhi::Pipeline> prefilterPipeline_{};
    rhi::Handle<rhi::Pipeline> brdfPipeline_{};
};

}  // namespace renderer::passes
