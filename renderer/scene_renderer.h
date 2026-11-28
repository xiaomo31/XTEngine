#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "renderer/graph/render_graph.h"
#include "renderer/passes/debug_hud_pass.h"
#include "renderer/passes/gpu_driven_culler.h"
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
    bool gpuDrivenActive = false;
};

// 新一代端到端场景渲染器：
// 串联 RenderGraph（含 R-01 Async Compute 重叠）、CommandContext、阶段拆分 DescriptorCache、
// ResourcePool、GPU-Driven IndirectDrawDispatcher、FpsCamera 与自绘 Debug/IME 叠加层。
// 严格仅依赖 rhi/core 与标准库，零原生 API 类型，帧内零全局阻塞。
class SceneRenderer {
public:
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
    bool IsGpuDrivenActive() const noexcept { return culler_.IsGpuDrivenActive(); }

private:
    [[nodiscard]] rhi::Result ExecuteFrameGraph(
        uint64_t frameIndex, float dtSeconds, uint32_t width, uint32_t height,
        rhi::Format outputFormat, bool isSwapChainTarget, uint32_t swapImageIndex,
        const rhi::SubmissionToken& swapImageReady, rhi::Handle<rhi::Texture> targetTex,
        rhi::ResourceState targetFinalState, rhi::SubmissionToken* outFinalToken);

    [[nodiscard]] rhi::Result EnsureOutputPipelines(rhi::Format outputFormat);
    rhi::Handle<rhi::TextureView> GetOrCreatePooledHdrView(rhi::Handle<rhi::Texture> hdrTex);

    rhi::Device& device_;
    rhi::Handle<rhi::SwapChain> swapChain_{};
    SceneRendererConfig config_{};
    bool initialized_ = false;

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
    passes::DebugHudPass hudPass_;

    struct FrameSlot {
        std::vector<std::unique_ptr<rhi::CommandContext>> workerContexts;
        std::vector<std::unique_ptr<rhi::CommandContext>> secondaryContexts;
        std::vector<rhi::SubmissionToken> inFlightTokens;
    };
    std::vector<FrameSlot> frameSlots_;

    // 静态常驻场景几何、实例与纹理
    std::vector<gpu_driven::GpuInstanceInput> cpuInstances_;
    rhi::Handle<rhi::Buffer> sceneVertexBuffer_{};
    rhi::Handle<rhi::Buffer> sceneIndexBuffer_{};
    rhi::Handle<rhi::Buffer> instanceBuffer_{};
    rhi::Handle<rhi::Texture> albedoTexture_{};
    rhi::Handle<rhi::TextureView> albedoView_{};
    rhi::Handle<rhi::Sampler> linearSampler_{};

    // 阶段拆分绑定布局与多 Pass 着色器/管线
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

    rhi::Handle<rhi::BindingLayout> postProcessBL_{};
    rhi::Handle<rhi::PipelineLayout> postProcessPL_{};
    rhi::Handle<rhi::Pipeline> postProcessPipeline_{};

    struct CachedViewEntry {
        uint32_t generation = 0;
        rhi::Handle<rhi::TextureView> view{};
    };
    std::unordered_map<uint32_t, CachedViewEntry> pooledHdrViews_;
};

}  // namespace renderer
