#pragma once

#include <array>
#include <cstdint>

#include "rhi/core/rhi.h"

namespace renderer::passes {

// M15：实时动态全局光照通道（半分辨率 SSGI + RayQuery 混合单次漫反射反弹 + 5x5 时空双边降噪 + 全分辨率合成）
class GiPass {
public:
    GiPass() = default;
    ~GiPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool IsRayQueryGiSupported() const noexcept { return rtGiSupported_; }

    // 确保半分辨率 RawGI 与双份乒乓历史纹理就绪；尺寸变化时自动重建并重置历史
    [[nodiscard]] rhi::Result EnsureTargets(uint32_t fullWidth, uint32_t fullHeight,
                                            bool& outResized);

    rhi::Handle<rhi::Texture> GetRawGiTexture() const noexcept { return rawGiTex_; }
    rhi::Handle<rhi::TextureView> GetRawGiView() const noexcept { return rawGiView_; }
    rhi::Handle<rhi::Texture> GetHistoryTexture(uint32_t slot) const noexcept {
        return history_[slot & 1u].texture;
    }
    rhi::Handle<rhi::TextureView> GetHistoryView(uint32_t slot) const noexcept {
        return history_[slot & 1u].view;
    }
    bool IsHistorySlotInitialized(uint32_t slot) const noexcept {
        return history_[slot & 1u].initializedOnce;
    }
    void MarkHistorySlotInitialized(uint32_t slot) noexcept {
        history_[slot & 1u].initializedOnce = true;
    }
    uint32_t GetHalfWidth() const noexcept { return halfW_; }
    uint32_t GetHalfHeight() const noexcept { return halfH_; }

    [[nodiscard]] rhi::Result RecordTrace(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::TextureView> hdrSceneView,
        rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> surfaceView,
        rhi::Handle<rhi::AccelerationStructure> sceneTlas, bool useRayQuery, float maxDistance,
        float thickness, float framePhase, float skyBounceWeight = 0.25f) const;

    [[nodiscard]] rhi::Result RecordDenoise(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::TextureView> depthView,
        rhi::Handle<rhi::TextureView> surfaceView, rhi::Handle<rhi::TextureView> velocityView,
        rhi::Handle<rhi::TextureView> fallbackZeroView, uint32_t prevSlot, uint32_t currSlot,
        bool historyValid, float temporalBlend = 0.80f) const;

    [[nodiscard]] rhi::Result RecordComposite(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::TextureView> litHdrView,
        rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> surfaceView,
        rhi::Handle<rhi::TextureView> outHdrView, uint32_t currSlot, uint32_t fullWidth,
        uint32_t fullHeight, float intensity, bool debugGiOnly) const;

private:
    struct HistorySlot {
        rhi::Handle<rhi::Texture> texture{};
        rhi::Handle<rhi::TextureView> view{};
        bool initializedOnce = false;
    };

    void DestroyTargets();

    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool rtGiSupported_ = false;

    uint32_t halfW_ = 0;
    uint32_t halfH_ = 0;
    rhi::Handle<rhi::Texture> rawGiTex_{};
    rhi::Handle<rhi::TextureView> rawGiView_{};
    std::array<HistorySlot, 2> history_{};

    rhi::Handle<rhi::Sampler> linearSampler_{};
    rhi::Handle<rhi::Sampler> pointSampler_{};

    rhi::Handle<rhi::Shader> traceSsgiCs_{};
    rhi::Handle<rhi::BindingLayout> traceSsgiBL_{};
    rhi::Handle<rhi::PipelineLayout> traceSsgiPL_{};
    rhi::Handle<rhi::Pipeline> traceSsgiPipeline_{};

    rhi::Handle<rhi::Shader> traceRtCs_{};
    rhi::Handle<rhi::BindingLayout> traceRtBL_{};
    rhi::Handle<rhi::PipelineLayout> traceRtPL_{};
    rhi::Handle<rhi::Pipeline> traceRtPipeline_{};

    rhi::Handle<rhi::Shader> denoiseCs_{};
    rhi::Handle<rhi::BindingLayout> denoiseBL_{};
    rhi::Handle<rhi::PipelineLayout> denoisePL_{};
    rhi::Handle<rhi::Pipeline> denoisePipeline_{};

    rhi::Handle<rhi::Shader> compositeCs_{};
    rhi::Handle<rhi::BindingLayout> compositeBL_{};
    rhi::Handle<rhi::PipelineLayout> compositePL_{};
    rhi::Handle<rhi::Pipeline> compositePipeline_{};
};

}  // namespace renderer::passes
