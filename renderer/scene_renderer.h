#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "renderer/graph/render_graph.h"
#include "renderer/passes/debug_hud_pass.h"
#include "renderer/passes/gpu_driven_culler.h"
#include "renderer/passes/meshlet_pass.h"
#include "renderer/scene/fps_camera.h"
#include "rhi/core/rhi.h"

namespace renderer {

struct SceneRendererConfig {
    uint32_t instanceCount = 64;
    uint32_t workerContextCount = 2;      // >1 时启用 RenderGraph::ExecuteParallel 多上下文并行录制
    bool useSecondaryInOpaquePass = true; // 主不透明通道内使用 Secondary CommandList 并行分片
    bool forceCpuCullingFallback = false;
    bool enableHudOverlay = true;
    bool enableCulledDiagnosticPass = true;

    // 高阶渲染特性开关（启用后按后端 Caps 自动协商激活，设备不支持时优雅降级）
    bool enableBindlessMaterials = false; // M8 BindlessHeap 多材质 GGX 微表面 PBR 着色
    bool enableRayTracedShadows = false;  // M9 动态 BLAS/TLAS + RayQuery 阴影与环境光遮蔽
    bool enableMeshletPipeline = false;   // R-03 Task + Mesh Shader 两级 GPU-Driven 剔除与渲染

    // 可选 glTF 2.0 / GLB 场景路径（为空时使用内置程序化立方体场景）
    std::string gltfModelPath;

    static SceneRendererConfig HighEnd() noexcept {
        SceneRendererConfig cfg{};
        cfg.enableBindlessMaterials = true;
        cfg.enableRayTracedShadows = true;
        cfg.enableMeshletPipeline = true;
        return cfg;
    }
};

struct SceneFrameTextState {
    bool imeActive = false;
    std::string imePreedit;
    uint32_t imeCursorOffset = 0;
    uint32_t imeSelectionLength = 0;
    std::string committedText;
    uint32_t droppedFileCount = 0;
};

struct SceneRendererStats {
    graph::RenderGraphStats graph{};
    uint64_t cmdContextHits = 0;
    uint64_t cmdContextMisses = 0;
    uint64_t descriptorCacheHits = 0;
    uint64_t descriptorCacheMisses = 0;
    uint64_t resourcePoolBufferHits = 0;
    uint64_t resourcePoolBufferMisses = 0;
    uint64_t resourcePoolTextureHits = 0;
    uint64_t resourcePoolTextureMisses = 0;
    uint32_t totalInstances = 0;
    uint32_t visibleInstances = 0;
    uint32_t totalMeshlets = 0;
    bool gltfLoaded = false;
    bool gpuDrivenActive = false;
    bool bindlessActive = false;
    bool rayTracedShadowsActive = false;
    bool meshletActive = false;
    bool meshletIndirectActive = false;
    uint32_t tlasBuildCount = 0;
    uint32_t tlasUpdateCount = 0;
};

// 新一代端到端场景渲染器：
// 串联 RenderGraph（含 R-01 Async Compute 重叠与 AccelerationStructure 依赖调度）、
// CommandContext、阶段拆分 DescriptorCache、ResourcePool、Bindless 多材质 GGX PBR、
// 动态 BLAS/TLAS + RayQuery 混合光追阴影/AO、R-03 数据驱动 Task+Mesh GPU-Driven 管线、
// glTF 2.0 / GLB 资产加载与自绘 HUD/IME 叠加层。
// 严格仅依赖 rhi/core 与标准库，零原生 API 类型，帧内零全局阻塞。
class SceneRenderer {
public:
    static constexpr uint32_t kPbrMaterialCount = 4;

    SceneRenderer(rhi::Device& device, rhi::Handle<rhi::SwapChain> swapChain = {},
                  const SceneRendererConfig& config = {});
    ~SceneRenderer();

    [[nodiscard]] rhi::Result Initialize(
        rhi::Format offscreenTargetFormat = rhi::Format::RGBA8Unorm);

    // 推进相机漫游输入与自绘文本/IME 状态
    void UpdateCamera(const scene::CameraInputState& input, float dtSeconds) noexcept;
    void SetTextOverlayState(const SceneFrameTextState& textState);

    scene::FpsCamera& GetCamera() noexcept { return camera_; }
    const scene::FpsCamera& GetCamera() const noexcept { return camera_; }
    const SceneRendererConfig& GetConfig() const noexcept { return config_; }

    // 交换链帧渲染入口（Acquire -> RenderGraph 多通道录制提交 -> Present）
    [[nodiscard]] rhi::Result RenderFrame(uint64_t frameIndex, float dtSeconds = 0.01667f);

    // 离屏纹理渲染入口（供无窗口自动化像素一致性与回读验证使用）
    [[nodiscard]] rhi::Result RenderToTexture(uint64_t frameIndex, float dtSeconds,
                                              rhi::Handle<rhi::Texture> targetTexture,
                                              rhi::ResourceState targetFinalState,
                                              rhi::SubmissionToken* outToken = nullptr);

    void OnResize(uint32_t width, uint32_t height);
    void ShutdownResources();

    SceneRendererStats GetLastFrameStats() const noexcept { return lastStats_; }
    bool IsGpuDrivenActive() const noexcept {
        return meshletPass_.IsMeshletActive() || culler_.IsGpuDrivenActive();
    }
    bool IsBindlessActive() const noexcept { return bindlessActive_; }
    bool IsRayTracedShadowsActive() const noexcept { return rayTracedShadowsActive_; }
    bool IsMeshletActive() const noexcept { return meshletPass_.IsMeshletActive(); }
    bool IsGltfLoaded() const noexcept { return gltfLoaded_; }
    uint32_t GetTotalMeshletCount() const noexcept { return totalClusterCount_; }

private:
    struct CachedViewEntry {
        uint32_t generation = 0;
        rhi::Handle<rhi::TextureView> view{};
    };

    [[nodiscard]] rhi::Result ExecuteFrameGraph(
        uint64_t frameIndex, float dtSeconds, uint32_t width, uint32_t height,
        rhi::Format outputFormat, bool isSwapChainTarget, uint32_t swapImageIndex,
        const rhi::SubmissionToken& swapImageReady, rhi::Handle<rhi::Texture> targetTex,
        rhi::ResourceState targetFinalState, rhi::SubmissionToken* outFinalToken);

    [[nodiscard]] rhi::Result EnsureOutputPipelines(rhi::Format outputFormat);
    rhi::Handle<rhi::TextureView> GetOrCreatePooledView(
        std::unordered_map<uint32_t, CachedViewEntry>& cache, rhi::Handle<rhi::Texture> tex,
        rhi::Format format, const char* debugName);

    rhi::Device& device_;
    rhi::Handle<rhi::SwapChain> swapChain_{};
    SceneRendererConfig config_{};
    bool initialized_ = false;

    bool anyHighEndRequested_ = false;
    bool useHighEndShading_ = false;
    bool bindlessActive_ = false;
    bool rayTracedShadowsActive_ = false;
    bool tlasBuiltOnce_ = false;
    uint32_t tlasBuildCount_ = 0;
    uint32_t tlasUpdateCount_ = 0;

    rhi::Format hdrFormat_ = rhi::Format::RGBA16Float;
    rhi::Format depthFormat_ = rhi::Format::D32Float;
    rhi::Format currentOutputFormat_ = rhi::Format::Undefined;

    scene::FpsCamera camera_{};
    SceneFrameTextState textState_{};
    SceneRendererStats lastStats_{};

    std::unique_ptr<rhi::DescriptorCache> descriptorCache_;
    std::unique_ptr<rhi::ResourcePool> resourcePool_;
    graph::RenderGraph renderGraph_;
    gpu_driven::IndirectDrawDispatcher culler_;
    passes::MeshletPass meshletPass_;
    passes::DebugHudPass hudPass_;

    struct FrameSlot {
        std::vector<std::unique_ptr<rhi::CommandContext>> workerContexts;
        std::vector<std::unique_ptr<rhi::CommandContext>> secondaryContexts;
        std::vector<rhi::SubmissionToken> inFlightTokens;
    };
    std::vector<FrameSlot> frameSlots_;

    // 静态常驻场景几何、实例、Meshlet 簇数据与基础纹理
    bool gltfLoaded_ = false;
    uint32_t materialCount_ = kPbrMaterialCount;
    uint32_t totalClusterCount_ = 0;
    std::vector<gpu_driven::GpuInstanceInput> cpuInstances_;
    std::vector<uint32_t> instanceMeshletCounts_;
    std::vector<uint32_t> instanceBlasIndices_;
    rhi::Handle<rhi::Buffer> sceneVertexBuffer_{};
    rhi::Handle<rhi::Buffer> sceneIndexBuffer_{};
    rhi::Handle<rhi::Buffer> instanceBuffer_{};
    rhi::Handle<rhi::Buffer> meshletDescBuffer_{};
    rhi::Handle<rhi::Buffer> meshletVertIndexBuffer_{};
    rhi::Handle<rhi::Buffer> meshletTriBuffer_{};
    rhi::Handle<rhi::Buffer> meshletClusterBuffer_{};
    rhi::Handle<rhi::Texture> albedoTexture_{};
    rhi::Handle<rhi::TextureView> albedoView_{};
    rhi::Handle<rhi::Sampler> linearSampler_{};
    rhi::Handle<rhi::Sampler> clampSampler_{};

    // Bindless 多材质 GGX PBR 资源（M8，支持程序化与 glTF 真实贴图）
    rhi::Handle<rhi::BindlessHeap> bindlessHeap_{};
    std::vector<rhi::Handle<rhi::Texture>> pbrTextures_;
    std::vector<rhi::Handle<rhi::TextureView>> pbrTextureViews_;
    rhi::Handle<rhi::Buffer> pbrMaterialBuffer_{};
    std::vector<rhi::BindlessIndex> allocatedBindlessIndices_;
    uint32_t bindlessSamplerSlot_ = 0;
    uint32_t bindlessMaterialBufSlot_ = 0;

    // 默认 1x1 白色阴影/AO 回退纹理与动态 BLAS/TLAS + RayQuery 阴影资源（M9）
    rhi::Handle<rhi::Texture> defaultShadowAoTex_{};
    rhi::Handle<rhi::TextureView> defaultShadowAoView_{};
    rhi::Handle<rhi::Buffer> blasPositionBuffer_{};
    rhi::Handle<rhi::Buffer> blasIndexBuffer_{};
    std::vector<rhi::Handle<rhi::AccelerationStructure>> primitiveBlases_;
    rhi::Handle<rhi::AccelerationStructure> sceneTlas_{};
    rhi::Handle<rhi::Shader> rtShadowCs_{};
    rhi::Handle<rhi::BindingLayout> rtShadowBL_{};
    rhi::Handle<rhi::PipelineLayout> rtShadowPL_{};
    rhi::Handle<rhi::Pipeline> rtShadowPipeline_{};

    // 经典阶段拆分绑定布局与多 Pass 着色器/管线
    rhi::Handle<rhi::Shader> depthVs_{};
    rhi::Handle<rhi::Shader> sceneVs_{};
    rhi::Handle<rhi::Shader> sceneFs_{};
    rhi::Handle<rhi::Shader> postVs_{};
    rhi::Handle<rhi::Shader> postFs_{};
    rhi::Handle<rhi::BindingLayout> sceneVertexBL_{};    // Set 0: Vertex Camera UBO + Instance SSBO
    rhi::Handle<rhi::BindingLayout> sceneFragmentBL_{};  // Set 1: Fragment Albedo Texture + Sampler
    rhi::Handle<rhi::PipelineLayout> depthPrepassPL_{};
    rhi::Handle<rhi::Pipeline> depthPrepassPipeline_{};
    rhi::Handle<rhi::PipelineLayout> opaqueScenePL_{};
    rhi::Handle<rhi::Pipeline> opaqueScenePipeline_{};

    // 高阶 PBR / Meshlet 共用绑定布局与管线
    rhi::Handle<rhi::Shader> highEndLitVs_{};
    rhi::Handle<rhi::Shader> highEndPbrFs_{};
    rhi::Handle<rhi::BindingLayout> highEndFrameBL_{};    // Set 0: Camera UBO + Instance SSBO (VS/FS/Task/Mesh)
    rhi::Handle<rhi::BindingLayout> highEndShadingBL_{};  // Set 1: ShadowAo + FallbackAlbedo + Sampler
    rhi::Handle<rhi::BindingLayout> bindlessTableBL_{};   // Set 2: Dedicated BindlessTable
    rhi::Handle<rhi::PipelineLayout> highEndDepthPL_{};
    rhi::Handle<rhi::Pipeline> highEndDepthPipeline_{};
    rhi::Handle<rhi::PipelineLayout> highEndOpaquePL_{};
    rhi::Handle<rhi::Pipeline> highEndOpaquePipeline_{};

    rhi::Handle<rhi::BindingLayout> postProcessBL_{};
    rhi::Handle<rhi::PipelineLayout> postProcessPL_{};
    rhi::Handle<rhi::Pipeline> postProcessPipeline_{};

    std::unordered_map<uint32_t, CachedViewEntry> pooledHdrViews_;
    std::unordered_map<uint32_t, CachedViewEntry> pooledDepthViews_;
    std::unordered_map<uint32_t, CachedViewEntry> pooledShadowAoViews_;
};

}  // namespace renderer
