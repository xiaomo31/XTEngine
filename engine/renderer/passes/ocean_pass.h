#pragma once

#include <cstdint>

#include "engine/rhi/core/descriptor_cache.h"
#include "engine/rhi/core/device.h"

namespace renderer::passes {

struct alignas(16) OceanUniformBlock {
    float params0[4] = {0.0f, 12.0f, 1.25f, 1.0f};      // timeSec, windSpeed, choppiness, amplitude
    float params1[4] = {-0.35f, 1.0f, 0.80f, 0.60f};    // waterLevel, turbidity, windDirX, windDirZ
    float params2[4] = {28.0f, 7.5f, 0.0f, 0.0f};       // patchL1, patchL2, skyMode, cloudBlend
    float sunColorAndDay[4] = {1.0f, 0.96f, 0.88f, 1.0f};
    float wakeParams[4] = {0.0f, 0.0f, 64.0f, 0.0f};    // wakeOriginX, wakeOriginZ, wakeWorldSize, wakeEnabled
};

// M23: GPU Compute 2D Radix-2 FFT Physical Ocean & Water Rendering Pass
// 1. Phillips/JONSWAP initial spectrum H0(k) (128x128 RGBA16Float)
// 2. Per-frame dispersion time evolution + 2-pass shared-memory 128-pt Radix-2 IFFT (Horizontal + Vertical)
// 3. Analytical finite-difference normal & Jacobian folding foam map
// 4. Adaptive 160x160 radial ocean surface with refraction, Beer-Lambert absorption, underwater caustics,
//    SSR + Hillaire SkyView/Clouds reflection, GGX sun glitter, SSS wave-crest scattering & shoreline foam.
class OceanPass {
public:
    static constexpr uint32_t kFftSize = 128u;
    static constexpr uint32_t kGridRes = 160u;
    static constexpr uint32_t kOceanVertexCount = kGridRes * kGridRes * 6u;

    rhi::Result Initialize(rhi::Device& device, rhi::Format hdrFormat, rhi::Format depthFormat);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool IsFftInitialized() const noexcept { return fftTexturesInitialized_; }

    void MarkSpectrumDirty() noexcept { spectrumDirty_ = true; }

    // Per-frame Compute pass: (re-bakes H0 if dirty) -> Evolve -> Horizontal IFFT -> Vertical IFFT -> Normal & Foam
    rhi::Result RecordFftUpdatePass(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                    rhi::Handle<rhi::Buffer> oceanUbo, float choppiness,
                                    float amplitude);

    // Graphics pass: draws adaptive FFT-displaced ocean mesh inside an active RenderPass (HDRColor + D32Float)
    rhi::Result RecordOceanDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                rhi::Handle<rhi::Buffer> cameraUbo,
                                rhi::Handle<rhi::Buffer> oceanUbo,
                                rhi::Handle<rhi::TextureView> opaqueColorView,
                                rhi::Handle<rhi::TextureView> sceneDepthCopyView,
                                rhi::Handle<rhi::TextureView> skyEnvView,
                                rhi::Handle<rhi::TextureView> volCloudsView,
                                uint32_t viewportWidth, uint32_t viewportHeight,
                                rhi::Handle<rhi::TextureView> waterWakeView = {});

    rhi::Handle<rhi::Texture> GetDisplacementTexture() const noexcept { return displacementTex_; }
    rhi::Handle<rhi::TextureView> GetDisplacementView() const noexcept { return displacementView_; }
    rhi::Handle<rhi::Texture> GetNormalFoamTexture() const noexcept { return normalFoamTex_; }
    rhi::Handle<rhi::TextureView> GetNormalFoamView() const noexcept { return normalFoamView_; }

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool spectrumBaked_ = false;
    bool spectrumDirty_ = true;
    bool fftTexturesInitialized_ = false;

    // 128x128 RGBA16Float FFT textures & views
    rhi::Handle<rhi::Texture> spectrumH0Tex_{};
    rhi::Handle<rhi::TextureView> spectrumH0View_{};
    rhi::Handle<rhi::Texture> specHDxTex_{};
    rhi::Handle<rhi::TextureView> specHDxView_{};
    rhi::Handle<rhi::Texture> specDzTex_{};
    rhi::Handle<rhi::TextureView> specDzView_{};
    rhi::Handle<rhi::Texture> fftTmpHDxTex_{};
    rhi::Handle<rhi::TextureView> fftTmpHDxView_{};
    rhi::Handle<rhi::Texture> fftTmpDzTex_{};
    rhi::Handle<rhi::TextureView> fftTmpDzView_{};
    rhi::Handle<rhi::Texture> displacementTex_{};
    rhi::Handle<rhi::TextureView> displacementView_{};
    rhi::Handle<rhi::Texture> normalFoamTex_{};
    rhi::Handle<rhi::TextureView> normalFoamView_{};

    rhi::Handle<rhi::Sampler> wrapLinearSampler_{};
    rhi::Handle<rhi::Sampler> clampLinearSampler_{};

    // Compute pipelines
    rhi::Handle<rhi::Shader> specInitCs_{};
    rhi::Handle<rhi::BindingLayout> specInitBL_{};
    rhi::Handle<rhi::PipelineLayout> specInitPL_{};
    rhi::Handle<rhi::Pipeline> specInitPso_{};

    rhi::Handle<rhi::Shader> specEvolveCs_{};
    rhi::Handle<rhi::BindingLayout> specEvolveBL_{};
    rhi::Handle<rhi::PipelineLayout> specEvolvePL_{};
    rhi::Handle<rhi::Pipeline> specEvolvePso_{};

    rhi::Handle<rhi::Shader> fftIfftCs_{};
    rhi::Handle<rhi::BindingLayout> fftIfftBL_{};
    rhi::Handle<rhi::PipelineLayout> fftIfftPL_{};
    rhi::Handle<rhi::Pipeline> fftIfftPso_{};

    rhi::Handle<rhi::Shader> normalFoamCs_{};
    rhi::Handle<rhi::BindingLayout> normalFoamBL_{};
    rhi::Handle<rhi::PipelineLayout> normalFoamPL_{};
    rhi::Handle<rhi::Pipeline> normalFoamPso_{};

    // Graphics pipeline
    rhi::Handle<rhi::Shader> waterVs_{};
    rhi::Handle<rhi::Shader> waterFs_{};
    rhi::Handle<rhi::BindingLayout> waterBL_{};
    rhi::Handle<rhi::PipelineLayout> waterPL_{};
    rhi::Handle<rhi::Pipeline> waterPso_{};
};

}  // namespace renderer::passes
