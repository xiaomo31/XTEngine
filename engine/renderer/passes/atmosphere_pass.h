#pragma once

#include <cstdint>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct alignas(16) AtmosphereUniformBlock {
    float sunDirAndIntensity[4] = {0.42f, 0.80f, 0.42f, 20.0f};
    float params0[4] = {0.0f, 0.52f, 1.0f, 0.65f};  // [timeSec, cloudCoverage, cloudDensity, windSpeed]
    float params1[4] = {1.0f, 0.80f, 1.0f, 0.0f};   // [multiScatterFactor, mieG, nightStars, frameAndHist]
    float sunColorAndDayFactor[4] = {1.0f, 0.96f, 0.88f, 1.0f};
};
static_assert(sizeof(AtmosphereUniformBlock) == 64,
              "AtmosphereUniformBlock must match std140 layout");

// M22：Hillaire 2020（UE5 同源）物理多散射大气 LUT + 3D Perlin-Worley 噪声实时体积云通道
// - 启动期一次性 Compute 烘焙 Transmittance LUT (256x64)、Multi-Scattering LUT (32x32) 与 64^3 3D 体积云噪声；
// - 每帧实时更新 Sky-View LUT (192x108，含瑞利/米氏/臭氧多散射与夜间星空) 及半分辨率时域重投影 3D 体积云。
class AtmospherePass {
public:
    static constexpr uint32_t kTransmittanceW = 256;
    static constexpr uint32_t kTransmittanceH = 64;
    static constexpr uint32_t kMultiScatterDim = 32;
    static constexpr uint32_t kSkyViewW = 192;
    static constexpr uint32_t kSkyViewH = 108;
    static constexpr uint32_t kCloudNoiseDim = 64;

    AtmospherePass() = default;
    ~AtmospherePass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool IsBaked() const noexcept { return baked_; }
    void MarkBaked() noexcept { baked_ = true; }

    [[nodiscard]] rhi::Result EnsureCloudTargets(uint32_t fullWidth, uint32_t fullHeight,
                                                 bool& outResized);

    // 启动期一次性烘焙 Transmittance -> MultiScatter 与 64x64x64 3D 体积云噪声纹理
    [[nodiscard]] rhi::Result RecordInitialBake(rhi::CommandList& cmd,
                                                rhi::DescriptorCache& descriptorCache) const;

    // 每帧更新 192x108 Hillaire 非线性 Sky-View LUT（供 SkyboxPass 与体积云环境光采样）
    [[nodiscard]] rhi::Result RecordSkyViewPass(rhi::CommandList& cmd,
                                                rhi::DescriptorCache& descriptorCache,
                                                rhi::Handle<rhi::Buffer> atmoUbo) const;

    // 每帧半分辨率 Ray-Marched 3D 体积云 + Beer-Powder 银边散射 + 时域重投影
    [[nodiscard]] rhi::Result RecordVolumetricCloudsPass(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> atmoUbo,
        rhi::Handle<rhi::TextureView> depthView, uint32_t prevSlot, uint32_t currSlot) const;

    rhi::Handle<rhi::Texture> GetTransmittanceTexture() const noexcept { return transmittanceTex_; }
    rhi::Handle<rhi::TextureView> GetTransmittanceView() const noexcept {
        return transmittanceView_;
    }
    rhi::Handle<rhi::Texture> GetSkyViewTexture() const noexcept { return skyViewTex_; }
    rhi::Handle<rhi::TextureView> GetSkyViewView() const noexcept { return skyViewView_; }
    rhi::Handle<rhi::Sampler> GetClampLinearSampler() const noexcept { return clampLinearSampler_; }

    rhi::Handle<rhi::Texture> GetCloudTexture(uint32_t slot) const noexcept {
        return cloudHistory_[slot & 1u].texture;
    }
    rhi::Handle<rhi::TextureView> GetCloudView(uint32_t slot) const noexcept {
        return cloudHistory_[slot & 1u].view;
    }
    bool IsCloudSlotInitialized(uint32_t slot) const noexcept {
        return cloudHistory_[slot & 1u].initialized;
    }
    void MarkCloudSlotInitialized(uint32_t slot) noexcept {
        cloudHistory_[slot & 1u].initialized = true;
    }

    // 物理太阳透射颜色与白昼因子估算（供昼夜系统、体积云照明与太阳直射光色同步）
    static void EvaluatePhysicalSunColor(float sunElevationDeg, float outRgb[3],
                                         float& outDayFactor) noexcept;

private:
    struct CloudSlot {
        rhi::Handle<rhi::Texture> texture{};
        rhi::Handle<rhi::TextureView> view{};
        bool initialized = false;
    };

    void DestroyCloudTargets();

    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool baked_ = false;

    rhi::Handle<rhi::Sampler> clampLinearSampler_{};
    rhi::Handle<rhi::Sampler> wrapLinearSampler_{};

    rhi::Handle<rhi::Texture> transmittanceTex_{};
    rhi::Handle<rhi::TextureView> transmittanceView_{};
    rhi::Handle<rhi::Texture> multiScatterTex_{};
    rhi::Handle<rhi::TextureView> multiScatterView_{};
    rhi::Handle<rhi::Texture> skyViewTex_{};
    rhi::Handle<rhi::TextureView> skyViewView_{};
    rhi::Handle<rhi::Texture> cloudNoiseTex_{};
    rhi::Handle<rhi::TextureView> cloudNoiseView_{};

    CloudSlot cloudHistory_[2]{};
    uint32_t cloudW_ = 0;
    uint32_t cloudH_ = 0;

    rhi::Handle<rhi::Shader> transCs_{};
    rhi::Handle<rhi::BindingLayout> transBL_{};
    rhi::Handle<rhi::PipelineLayout> transPL_{};
    rhi::Handle<rhi::Pipeline> transPso_{};

    rhi::Handle<rhi::Shader> multiCs_{};
    rhi::Handle<rhi::BindingLayout> multiBL_{};
    rhi::Handle<rhi::PipelineLayout> multiPL_{};
    rhi::Handle<rhi::Pipeline> multiPso_{};

    rhi::Handle<rhi::Shader> skyViewCs_{};
    rhi::Handle<rhi::BindingLayout> skyViewBL_{};
    rhi::Handle<rhi::PipelineLayout> skyViewPL_{};
    rhi::Handle<rhi::Pipeline> skyViewPso_{};

    rhi::Handle<rhi::Shader> cloudNoiseCs_{};
    rhi::Handle<rhi::BindingLayout> cloudNoiseBL_{};
    rhi::Handle<rhi::PipelineLayout> cloudNoisePL_{};
    rhi::Handle<rhi::Pipeline> cloudNoisePso_{};

    rhi::Handle<rhi::Shader> cloudsCs_{};
    rhi::Handle<rhi::BindingLayout> cloudsBL_{};
    rhi::Handle<rhi::PipelineLayout> cloudsPL_{};
    rhi::Handle<rhi::Pipeline> cloudsPso_{};
};

}  // namespace renderer::passes
