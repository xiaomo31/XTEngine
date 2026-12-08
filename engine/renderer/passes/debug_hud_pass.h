#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct HudGpuPassEntry {
    std::string name;
    float durationMs = 0.0f;
    bool isAsyncCompute = false;
};

struct HudOverlayData {
    uint64_t frameIndex = 0;
    float deltaTimeMs = 16.67f;

    float cameraPos[3] = {0.0f, 0.0f, 0.0f};
    float cameraYawDeg = 0.0f;
    float cameraPitchDeg = 0.0f;

    uint32_t totalInstances = 0;
    uint32_t visibleInstances = 0;
    uint32_t livePasses = 0;
    uint32_t culledPasses = 0;
    uint32_t submissionBatches = 0;
    uint32_t asyncOverlapPasses = 0;

    uint64_t cmdPoolHits = 0;
    uint64_t descCacheHits = 0;
    uint64_t resPoolHits = 0;

    bool gpuDrivenActive = false;
    bool parallelRecording = false;
    bool bindlessActive = false;
    bool rayTracedShadowsActive = false;
    bool meshletActive = false;
    bool gtaoActive = false;
    bool autoExposureActive = false;
    float adaptedExposure = 1.0f;
    bool csmActive = false;
    bool ssrActive = false;
    bool clusteredLightsActive = false;
    uint32_t activeClusterLights = 0;
    bool animationActive = false;
    bool animationPaused = false;
    uint32_t animationBoneCount = 0;
    bool volumetricFogActive = false;
    bool motionVectorsActive = false;
    bool giActive = false;
    // M16：电影级后处理与 TAAU 状态
    bool motionBlurActive = false;
    bool dofActive = false;
    float renderScale = 1.0f;
    std::string toneMapLabel = "ACES";
    std::string lutLabel = "NEUTRAL";
    // M17：混合硬件光追反射与局部光源阴影状态
    bool rtReflectionsActive = false;
    bool localLightShadowsActive = false;
    uint32_t activeLocalShadowLights = 0;
    // M20：3 级 GPU-Driven LOD 与硬件压缩纹理状态
    bool lodActive = false;
    uint32_t gpuLod0Count = 0;
    uint32_t gpuLod1Count = 0;
    uint32_t gpuLod2Count = 0;
    std::string compressedTexLabel;
    float textureCompressionRatio = 1.0f;
    // M21：Visibility Buffer 管线激活状态
    bool visBufferActive = false;
    // M22：物理大气与 3D 体积云状态
    bool atmosphereActive = false;
    bool volumetricCloudsActive = false;
    // M23：GPU Compute FFT 物理海洋状态
    bool oceanActive = false;
    // M24 / E9：GPU Compute 粒子特效状态
    bool particlesActive = false;
    // M25 / E10：CDLOD 岛屿地形与风吹草地状态
    bool terrainActive = false;

    // M11：当前 Debug 视图与实时 GPU Profiler 数据
    std::string debugViewLabel = "FINAL";
    bool showGpuProfiler = false;
    bool gpuProfilerValid = false;
    float totalGpuMs = 0.0f;
    float spanGpuMs = 0.0f;
    std::vector<HudGpuPassEntry> gpuPasses;
    std::vector<float> cpuFrameHistoryMs;
    std::vector<float> gpuFrameHistoryMs;

    // 自绘文本 / IME 输入叠加状态（由上层从 TextAndClipboardService 同步）
    bool imeActive = false;
    std::string imePreedit;
    uint32_t imeCursorOffset = 0;
    uint32_t imeSelectionLength = 0;
    std::string committedText;
    uint32_t droppedFileCount = 0;
    // E12：设为 true 时仅绘制 extraVertices（供纯 SDF / Flex UI 视图或自动化测试隔离对比使用）
    bool suppressDefaultPanel = false;
};

struct HudVertex {
    float x = 0.0f;
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};
static_assert(sizeof(HudVertex) == 32, "HudVertex must be tightly packed 32 bytes");

class DebugHudPass {
public:
    DebugHudPass() = default;
    ~DebugHudPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device, rhi::Format targetFormat);
    [[nodiscard]] rhi::Result EnsureTargetFormat(rhi::Format targetFormat);
    void Shutdown();

    rhi::Handle<rhi::Texture> GetFontAtlasTexture() const noexcept { return fontAtlasTex_; }
    rhi::Handle<rhi::Texture> GetSdfAtlasTexture() const noexcept { return sdfAtlasTex_; }
    void MarkAtlasUploaded() noexcept {
        atlasNeedsInitialBarrier_ = false;
        sdfAtlasNeedsInitialBarrier_ = false;
        sdfTexInitialized_ = true;
    }
    uint32_t GetLastVertexCount() const noexcept { return lastVertexCount_; }

    // E12：提交动态更新的 R8Unorm SDF 矢量字形图集像素（零 WaitIdle，帧内经池化 Staging 上传）
    void StageSdfAtlas(uint32_t width, uint32_t height, std::span<const uint8_t> r8Pixels);
    bool HasPendingSdfUpload() const noexcept { return sdfUploadPending_; }
    uint32_t GetSdfAtlasWidth() const noexcept { return sdfAtlasW_; }
    uint32_t GetSdfAtlasHeight() const noexcept { return sdfAtlasH_; }

    [[nodiscard]] rhi::Result PrepareSdfAtlasUpload(rhi::ResourcePool& resourcePool,
                                                    rhi::Handle<rhi::Buffer>& outPooledStaging);

    // 生成本帧 2D 面板与 5x7 位图字符顶点（可附加外部交互 UI / SDF 文本顶点合批），并从 ResourcePool 获取并填充 Upload 顶点缓冲
    [[nodiscard]] rhi::Result PrepareFrameVertices(
        rhi::ResourcePool& resourcePool, uint32_t fbWidth, uint32_t fbHeight,
        const HudOverlayData& data, rhi::Handle<rhi::Buffer>& outPooledVb,
        std::span<const HudVertex> extraVertices = {});

    // 在目标颜色附件视图上以 Alpha 混合叠加绘制自绘调试面板、Flex UI 与 SDF 中英矢量文本（单 DrawCall）
    [[nodiscard]] rhi::Result RecordOverlay(rhi::CommandList& cmd,
                                            rhi::DescriptorCache& descriptorCache,
                                            rhi::Handle<rhi::TextureView> targetView,
                                            uint32_t fbWidth, uint32_t fbHeight,
                                            rhi::Handle<rhi::Buffer> vertexBuffer,
                                            rhi::Handle<rhi::Buffer> sdfStagingBuffer = {});

private:
    struct RetiredSdfTexture {
        rhi::Handle<rhi::Texture> tex{};
        rhi::Handle<rhi::TextureView> view{};
    };

    [[nodiscard]] rhi::Result RebuildPipeline(rhi::Format targetFormat);
    [[nodiscard]] rhi::Result EnsureSdfAtlasTexture(uint32_t width, uint32_t height);

    rhi::Device* device_ = nullptr;
    rhi::Format currentTargetFormat_ = rhi::Format::Undefined;
    bool atlasNeedsInitialBarrier_ = false;
    bool sdfAtlasNeedsInitialBarrier_ = false;
    bool sdfTexInitialized_ = false;
    bool sdfUploadPending_ = false;
    uint32_t sdfAtlasW_ = 0;
    uint32_t sdfAtlasH_ = 0;
    uint32_t pendingSdfW_ = 0;
    uint32_t pendingSdfH_ = 0;
    uint32_t lastVertexCount_ = 0;

    std::vector<HudVertex> cpuVertices_;
    std::vector<uint8_t> pendingSdfPixels_;
    std::vector<RetiredSdfTexture> retiredSdfTextures_;

    rhi::Handle<rhi::Texture> fontAtlasTex_{};
    rhi::Handle<rhi::TextureView> fontAtlasView_{};
    rhi::Handle<rhi::Sampler> nearestSampler_{};
    rhi::Handle<rhi::Texture> sdfAtlasTex_{};
    rhi::Handle<rhi::TextureView> sdfAtlasView_{};
    rhi::Handle<rhi::Sampler> linearSampler_{};
    rhi::Handle<rhi::Shader> hudVs_{};
    rhi::Handle<rhi::Shader> hudFs_{};
    rhi::Handle<rhi::BindingLayout> bindingLayout_{};
    rhi::Handle<rhi::PipelineLayout> pipelineLayout_{};
    rhi::Handle<rhi::Pipeline> pipeline_{};
};

}  // namespace renderer::passes
