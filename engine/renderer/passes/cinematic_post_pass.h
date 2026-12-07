#pragma once

#include <array>
#include <cstdint>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

enum class ToneMapOperator : uint32_t {
    Aces = 0,
    AgX = 1,
    AgXPunchy = 2,
    Count = 3,
};

inline const char* ToneMapOperatorName(ToneMapOperator op) noexcept {
    switch (op) {
        case ToneMapOperator::Aces: return "ACES";
        case ToneMapOperator::AgX: return "AGX";
        case ToneMapOperator::AgXPunchy: return "AGX-PUNCH";
        case ToneMapOperator::Count: break;
    }
    return "ACES";
}

enum class ColorGradingPreset : uint32_t {
    Neutral = 0,
    FilmicWarm = 1,
    CyberTealOrange = 2,
    NoirMonochrome = 3,
    Count = 4,
};

inline const char* ColorGradingPresetName(ColorGradingPreset p) noexcept {
    switch (p) {
        case ColorGradingPreset::Neutral: return "NEUTRAL";
        case ColorGradingPreset::FilmicWarm: return "WARM";
        case ColorGradingPreset::CyberTealOrange: return "TEAL-ORG";
        case ColorGradingPreset::NoirMonochrome: return "NOIR";
        case ColorGradingPreset::Count: break;
    }
    return "NEUTRAL";
}

struct alignas(16) PostGradingUboData {
    float toneAndLut[4] = {0.0f, 0.0f, 16.0f, 0.0f};     // x=toneMapMode, y=lutStrength, z=lutSize, w=timeSec
    float colorBalance[4] = {0.0f, 0.0f, 1.0f, 1.0f};    // x=temperature, y=tint, z=saturation, w=contrast
    float lensEffects[4] = {0.0f, 0.0f, 0.0f, 0.0f};     // x=chromaticAberration, y=filmGrain, z/w=pad
};
static_assert(sizeof(PostGradingUboData) == 48, "PostGradingUboData must match std140 PostGradingUBO");

// M16 电影级后处理通道套件：
//   1. Tile-based 逐像素动态运动模糊（16x16 TileMax + 3x3 NeighborMax + McGuire 深度感知双向软收集）
//   2. 物理薄透镜散景景深（全分辨率有符号 CoC + 半分辨率 16-tap Vogel Disk 前/背景分离散景 + 全分辨率合成）
//   3. 16x16x16 3D Color Grading LUT 银行（Neutral / FilmicWarm / CyberTealOrange / NoirMonochrome）
class CinematicPostPass {
public:
    static constexpr uint32_t kMotionTileSize = 16u;
    static constexpr uint32_t kLutDim = 16u;
    static constexpr uint32_t kLutCount = static_cast<uint32_t>(ColorGradingPreset::Count);

    CinematicPostPass() = default;
    ~CinematicPostPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsMotionBlurSupported() const noexcept { return motionBlurSupported_; }
    bool IsDofSupported() const noexcept { return dofSupported_; }
    bool IsLutSupported() const noexcept { return lutSupported_; }

    // 确保指定显示分辨率的运动模糊 Tile 缓冲与景深 CoC/半分辨率 Bokeh 缓冲就绪
    [[nodiscard]] rhi::Result EnsureTargets(uint32_t displayWidth, uint32_t displayHeight,
                                            bool needMotionBlur, bool needDof);

    // 录制 16x16 TileMax 速度场降采样
    [[nodiscard]] rhi::Result RecordMotionBlurTileMax(rhi::CommandList& cmd,
                                                      rhi::DescriptorCache& descriptorCache,
                                                      rhi::Handle<rhi::Buffer> cameraUbo,
                                                      rhi::Handle<rhi::TextureView> velocityView,
                                                      rhi::Handle<rhi::TextureView> depthView,
                                                      rhi::Handle<rhi::TextureView> fallbackBlackView,
                                                      bool hasVelocityTex, float shutterScale,
                                                      float maxBlurPixels, uint32_t displayWidth,
                                                      uint32_t displayHeight) const;

    // 录制 3x3 NeighborMax 邻域最大速度膨胀
    [[nodiscard]] rhi::Result RecordMotionBlurNeighborMax(rhi::CommandList& cmd,
                                                          rhi::DescriptorCache& descriptorCache,
                                                          rhi::Handle<rhi::Buffer> cameraUbo,
                                                          rhi::Handle<rhi::TextureView> depthView,
                                                          float shutterScale, float maxBlurPixels,
                                                          uint32_t displayWidth,
                                                          uint32_t displayHeight) const;

    // 录制 McGuire 深度感知双向运动模糊收集
    [[nodiscard]] rhi::Result RecordMotionBlurGather(rhi::CommandList& cmd,
                                                     rhi::DescriptorCache& descriptorCache,
                                                     rhi::Handle<rhi::Buffer> cameraUbo,
                                                     rhi::Handle<rhi::TextureView> hdrInView,
                                                     rhi::Handle<rhi::TextureView> velocityView,
                                                     rhi::Handle<rhi::TextureView> depthView,
                                                     rhi::Handle<rhi::TextureView> fallbackBlackView,
                                                     rhi::Handle<rhi::TextureView> outHdrView,
                                                     bool hasVelocityTex, float shutterScale,
                                                     float maxBlurPixels, float framePhase,
                                                     uint32_t displayWidth,
                                                     uint32_t displayHeight) const;

    // 录制全分辨率薄透镜有符号 CoC（Circle of Confusion）计算
    [[nodiscard]] rhi::Result RecordDofCoc(rhi::CommandList& cmd,
                                           rhi::DescriptorCache& descriptorCache,
                                           rhi::Handle<rhi::Buffer> cameraUbo,
                                           rhi::Handle<rhi::TextureView> depthView,
                                           float focusDistance, float focusRange,
                                           float nearRangeScale = 0.65f,
                                           float maxCoc = 1.0f) const;

    // 录制半分辨率 16-tap Vogel Disk 前/背景分离散景卷积
    [[nodiscard]] rhi::Result RecordDofBokeh(rhi::CommandList& cmd,
                                             rhi::DescriptorCache& descriptorCache,
                                             rhi::Handle<rhi::TextureView> hdrInView,
                                             float maxRadiusPx, float bokehBoost,
                                             float framePhase) const;

    // 录制全分辨率景深合成（或输出 CoC 焦平面诊断热力图）
    [[nodiscard]] rhi::Result RecordDofComposite(rhi::CommandList& cmd,
                                                 rhi::DescriptorCache& descriptorCache,
                                                 rhi::Handle<rhi::TextureView> sharpHdrView,
                                                 rhi::Handle<rhi::TextureView> outHdrView,
                                                 float strength, bool debugCocOnly) const;

    rhi::Handle<rhi::Sampler> GetLinearClampSampler() const noexcept {
        return linearClampSampler_;
    }
    rhi::Handle<rhi::Texture> GetTileMaxTexture() const noexcept { return tileMaxTex_; }
    rhi::Handle<rhi::Texture> GetNeighborMaxTexture() const noexcept { return neighborMaxTex_; }
    rhi::Handle<rhi::Texture> GetCocTexture() const noexcept { return cocTex_; }
    rhi::Handle<rhi::Texture> GetBokehHalfTexture() const noexcept { return bokehHalfTex_; }

    rhi::Handle<rhi::Texture> GetLutTexture(ColorGradingPreset preset) const noexcept {
        const uint32_t idx = static_cast<uint32_t>(preset) % kLutCount;
        return lutTextures_[idx];
    }
    rhi::Handle<rhi::TextureView> GetLutView(ColorGradingPreset preset) const noexcept {
        const uint32_t idx = static_cast<uint32_t>(preset) % kLutCount;
        return lutViews_[idx];
    }

private:
    void DestroyMotionTargets();
    void DestroyDofTargets();
    void BuildPresetLutData(ColorGradingPreset preset, std::array<uint8_t, kLutDim * kLutDim * kLutDim * 4>& out) const;

    rhi::Device* device_ = nullptr;
    bool motionBlurSupported_ = false;
    bool dofSupported_ = false;
    bool lutSupported_ = false;

    uint32_t motionW_ = 0;
    uint32_t motionH_ = 0;
    uint32_t tileW_ = 0;
    uint32_t tileH_ = 0;

    uint32_t dofW_ = 0;
    uint32_t dofH_ = 0;
    uint32_t bokehHalfW_ = 0;
    uint32_t bokehHalfH_ = 0;

    rhi::Handle<rhi::Sampler> pointClampSampler_{};
    rhi::Handle<rhi::Sampler> linearClampSampler_{};

    // Motion Blur
    rhi::Handle<rhi::Shader> mbTileCs_{};
    rhi::Handle<rhi::Shader> mbGatherCs_{};
    rhi::Handle<rhi::BindingLayout> mbTileBL_{};
    rhi::Handle<rhi::BindingLayout> mbGatherBL_{};
    rhi::Handle<rhi::PipelineLayout> mbTilePL_{};
    rhi::Handle<rhi::PipelineLayout> mbGatherPL_{};
    rhi::Handle<rhi::Pipeline> mbTilePipeline_{};
    rhi::Handle<rhi::Pipeline> mbGatherPipeline_{};
    rhi::Handle<rhi::Texture> tileMaxTex_{};
    rhi::Handle<rhi::TextureView> tileMaxView_{};
    rhi::Handle<rhi::Texture> neighborMaxTex_{};
    rhi::Handle<rhi::TextureView> neighborMaxView_{};

    // Depth of Field
    rhi::Handle<rhi::Shader> dofCocCs_{};
    rhi::Handle<rhi::Shader> dofBokehCs_{};
    rhi::Handle<rhi::Shader> dofCompCs_{};
    rhi::Handle<rhi::BindingLayout> dofCocBL_{};
    rhi::Handle<rhi::BindingLayout> dofBokehBL_{};
    rhi::Handle<rhi::BindingLayout> dofCompBL_{};
    rhi::Handle<rhi::PipelineLayout> dofCocPL_{};
    rhi::Handle<rhi::PipelineLayout> dofBokehPL_{};
    rhi::Handle<rhi::PipelineLayout> dofCompPL_{};
    rhi::Handle<rhi::Pipeline> dofCocPipeline_{};
    rhi::Handle<rhi::Pipeline> dofBokehPipeline_{};
    rhi::Handle<rhi::Pipeline> dofCompPipeline_{};
    rhi::Handle<rhi::Texture> cocTex_{};
    rhi::Handle<rhi::TextureView> cocView_{};
    rhi::Handle<rhi::Texture> bokehHalfTex_{};
    rhi::Handle<rhi::TextureView> bokehHalfView_{};

    // 3D Color Grading LUT Bank
    std::array<rhi::Handle<rhi::Texture>, kLutCount> lutTextures_{};
    std::array<rhi::Handle<rhi::TextureView>, kLutCount> lutViews_{};
};

}  // namespace renderer::passes
