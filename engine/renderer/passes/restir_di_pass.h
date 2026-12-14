#pragma once

#include <array>
#include <cstdint>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct alignas(16) RestirReservoirGpu {
    uint32_t lightIndex = 0xFFFFFFFFu;
    float weightSum = 0.0f;
    float W = 0.0f;
    uint32_t M = 0u;
    float hitLightPosAndPdf[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(RestirReservoirGpu) == 32, "RestirReservoirGpu must be 32 bytes (std430)");

// M28 / ENG-E18：硬件光追 ReSTIR DI 多光源时空蓄水池重采样通道
//   1) RestirInitialPass（半分辨率）：8 候选分层 RIS + 初始 RayQuery 可见性剔除
//   2) RestirTemporalSpatialPass（半分辨率）：M14 运动矢量/深度法线时域复用（M<=20）+ 3x3 空域复用
//   3) RestirResolvePass（全分辨率）：双边邻域选样 + IGN 软阴影 RayQuery 验证 + 合成 / 第 24 视图 RESTIR
// 无 RayQuery 能力设备下 Initialize 安全返回 Success 且 IsSupported()==false，渲染器自动回退 Clustered Forward+。
class RestirDiPass {
public:
    static constexpr uint32_t kMaxLights = 1024u;
    static constexpr uint32_t kMaxHistoryM = 20u;

    RestirDiPass() = default;
    ~RestirDiPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    [[nodiscard]] rhi::Result EnsureTargets(uint32_t fullWidth, uint32_t fullHeight,
                                            bool& outResized);

    uint32_t GetHalfWidth() const noexcept { return halfW_; }
    uint32_t GetHalfHeight() const noexcept { return halfH_; }
    uint64_t GetReservoirBufferBytes() const noexcept { return reservoirBufferBytes_; }

    rhi::Handle<rhi::Buffer> GetInitialReservoirBuffer() const noexcept {
        return initialReservoirBuf_;
    }
    rhi::Handle<rhi::Buffer> GetHistoryReservoirBuffer(uint32_t slot) const noexcept {
        return historyReservoirBuf_[slot & 1u];
    }
    rhi::Handle<rhi::Texture> GetGeoHistoryTexture(uint32_t slot) const noexcept {
        return geoHistory_[slot & 1u].texture;
    }
    rhi::Handle<rhi::TextureView> GetGeoHistoryView(uint32_t slot) const noexcept {
        return geoHistory_[slot & 1u].view;
    }

    bool IsHistorySlotInitialized(uint32_t slot) const noexcept {
        return geoHistory_[slot & 1u].initializedOnce;
    }
    void MarkHistorySlotInitialized(uint32_t slot) noexcept {
        geoHistory_[slot & 1u].initializedOnce = true;
    }
    void ResetHistory() noexcept {
        geoHistory_[0].initializedOnce = false;
        geoHistory_[1].initializedOnce = false;
    }

    [[nodiscard]] rhi::Result RecordInitial(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> clusterLightBuf,
        uint64_t clusterLightBufBytes, rhi::Handle<rhi::TextureView> depthView,
        rhi::Handle<rhi::TextureView> surfaceView,
        rhi::Handle<rhi::AccelerationStructure> sceneTlas, uint32_t lightCount,
        uint32_t frameIndex) const;

    [[nodiscard]] rhi::Result RecordTemporalSpatial(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> clusterLightBuf,
        uint64_t clusterLightBufBytes, rhi::Handle<rhi::TextureView> depthView,
        rhi::Handle<rhi::TextureView> surfaceView, rhi::Handle<rhi::TextureView> velocityView,
        rhi::Handle<rhi::TextureView> fallbackZeroView, uint32_t prevSlot, uint32_t currSlot,
        bool historyValid, uint32_t lightCount, uint32_t frameIndex) const;

    // debugMode: 0 = 叠加合成至 HDR, 1 = 第 24 诊断视图 RESTIR 蓄水池热力图
    [[nodiscard]] rhi::Result RecordResolve(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> clusterLightBuf,
        uint64_t clusterLightBufBytes, rhi::Handle<rhi::TextureView> litHdrView,
        rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> surfaceView,
        rhi::Handle<rhi::TextureView> outHdrView,
        rhi::Handle<rhi::AccelerationStructure> sceneTlas, uint32_t currSlot, uint32_t fullWidth,
        uint32_t fullHeight, uint32_t lightCount, uint32_t frameIndex, float intensity,
        uint32_t debugMode, float softDiskScale = 0.03f, float maxFirefly = 24.0f) const;

private:
    struct GeoHistorySlot {
        rhi::Handle<rhi::Texture> texture{};
        rhi::Handle<rhi::TextureView> view{};
        bool initializedOnce = false;
    };

    void DestroyTargets();

    rhi::Device* device_ = nullptr;
    bool supported_ = false;

    uint32_t halfW_ = 0u;
    uint32_t halfH_ = 0u;
    uint64_t reservoirBufferBytes_ = 0u;

    rhi::Handle<rhi::Buffer> initialReservoirBuf_{};
    std::array<rhi::Handle<rhi::Buffer>, 2> historyReservoirBuf_{};
    std::array<GeoHistorySlot, 2> geoHistory_{};

    rhi::Handle<rhi::Sampler> pointSampler_{};

    rhi::Handle<rhi::Shader> initialCs_{};
    rhi::Handle<rhi::BindingLayout> initialBL_{};
    rhi::Handle<rhi::PipelineLayout> initialPL_{};
    rhi::Handle<rhi::Pipeline> initialPipeline_{};

    rhi::Handle<rhi::Shader> reuseCs_{};
    rhi::Handle<rhi::BindingLayout> reuseBL_{};
    rhi::Handle<rhi::PipelineLayout> reusePL_{};
    rhi::Handle<rhi::Pipeline> reusePipeline_{};

    rhi::Handle<rhi::Shader> resolveCs_{};
    rhi::Handle<rhi::BindingLayout> resolveBL_{};
    rhi::Handle<rhi::PipelineLayout> resolvePL_{};
    rhi::Handle<rhi::Pipeline> resolvePipeline_{};
};

}  // namespace renderer::passes
