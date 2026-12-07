#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "engine/renderer/passes/clustered_light_pass.h"
#include "engine/renderer/passes/gpu_driven_culler.h"
#include "engine/renderer/scene/fps_camera.h"
#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct alignas(16) LocalShadowUniformBlock {
    scene::Mat4 lightViewProj[4]{};
    float atlasRects[4][4] = {
        {0.0f, 0.0f, 0.5f, 0.5f},
        {0.5f, 0.0f, 0.5f, 0.5f},
        {0.0f, 0.5f, 0.5f, 0.5f},
        {0.5f, 0.5f, 0.5f, 0.5f},
    };
    uint32_t lightIndices[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    float shadowParams[4] = {0.0f, 0.0012f, 1.5f, 1024.0f};  // x=activeCount, y=bias, z=pcf, w=atlasSize
};
static_assert(sizeof(LocalShadowUniformBlock) == 352,
              "LocalShadowUniformBlock must match GLSL std140");

// M17：局部聚光灯 / 点光源实时阴影通道（双路径：硬件 RayQuery 全向/聚光软阴影 + 2x2 1024x1024 透视阴影图集）
//   - 从 Clustered Forward+ 光源表挑选最多 4 盏主局部光源，将槽位 0..3 写入 ClusterLightGpu::outerCosAndType[2]；
//   - 路径 A（RayQuery 硬件）：Compute 2-tap IGN 软阴影直接输出 4 通道 RGBA8Unorm 屏幕空间掩码（支持点光源+聚光灯）；
//   - 路径 B（无光追通用 / Atlas 模式）：2x2 透视深度图集渲染 + 4-tap IGN 旋转 PCF 输出同格式 4 通道掩码；
//   - 同时向 Froxel 3D 体积雾提供局部光源阴影可见性，支持彩色聚光灯/点光源实时阴影光束。
class LocalShadowPass {
public:
    static constexpr uint32_t kMaxShadowLights = 4u;
    static constexpr uint32_t kAtlasSize = 1024u;
    static constexpr uint32_t kTileSize = kAtlasSize / 2u;  // 512x512 per spotlight

    LocalShadowPass() = default;
    ~LocalShadowPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device, rhi::Format depthFormat);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool IsRayQuerySupported() const noexcept { return rtSupported_; }

    // 确保指定内部渲染分辨率的 4 通道 RGBA8Unorm 屏幕空间局部阴影掩码纹理就绪
    [[nodiscard]] rhi::Result EnsureMaskTarget(uint32_t width, uint32_t height, bool& outResized);

    // 从 Clustered 光源列表挑选最多 4 盏投射阴影的光源（优先聚光灯；启用 RT 时兼容点光源），
    // 并原地写入 outerCosAndType[2] = shadowSlot (0..3 或 -1) 及填充 LocalShadowUniformBlock。
    // 返回实际激活的局部阴影光源数量。
    static uint32_t SelectShadowLights(std::vector<ClusterLightGpu>& lights, bool allowPointLights,
                                       LocalShadowUniformBlock& outUbo) noexcept;

    // 录制 2x2 透视阴影图集深度渲染（无光追路径 / --prefer-local-atlas 使用）
    [[nodiscard]] rhi::Result RecordAtlasDepth(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> localShadowUbo, rhi::Handle<rhi::Buffer> instanceBuffer,
        rhi::Handle<rhi::Buffer> vertexBuffer, rhi::Handle<rhi::Buffer> indexBuffer,
        const std::vector<gpu_driven::GpuInstanceInput>& instances,
        const std::vector<uint8_t>& instanceIsTransparent, uint32_t activeCount,
        const LocalShadowUniformBlock& ubo) const;

    // 录制 4 通道 RGBA8Unorm 屏幕空间局部光源阴影解析（RayQuery 或 Atlas PCF 双路径）
    [[nodiscard]] rhi::Result RecordResolve(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> localShadowUbo,
        rhi::Handle<rhi::Buffer> clusterLightBuffer, rhi::Handle<rhi::TextureView> depthView,
        rhi::Handle<rhi::AccelerationStructure> sceneTlas, bool useRayQuery, uint32_t width,
        uint32_t height) const;

    rhi::Handle<rhi::Texture> GetAtlasTexture() const noexcept { return atlasTex_; }
    rhi::Handle<rhi::TextureView> GetAtlasView() const noexcept { return atlasView_; }
    rhi::Handle<rhi::Texture> GetMaskTexture() const noexcept { return maskTex_; }
    rhi::Handle<rhi::TextureView> GetMaskView() const noexcept { return maskView_; }

private:
    void DestroyMaskTarget();

    rhi::Device* device_ = nullptr;
    rhi::Format depthFormat_ = rhi::Format::D32Float;
    bool supported_ = false;
    bool rtSupported_ = false;

    uint32_t maskW_ = 0;
    uint32_t maskH_ = 0;

    rhi::Handle<rhi::Sampler> pointClampSampler_{};
    rhi::Handle<rhi::Texture> atlasTex_{};
    rhi::Handle<rhi::TextureView> atlasView_{};
    rhi::Handle<rhi::Texture> maskTex_{};
    rhi::Handle<rhi::TextureView> maskView_{};

    // Atlas Depth Pass
    rhi::Handle<rhi::Shader> depthVs_{};
    rhi::Handle<rhi::BindingLayout> depthBL_{};
    rhi::Handle<rhi::PipelineLayout> depthPL_{};
    rhi::Handle<rhi::Pipeline> depthPipeline_{};

    // Resolve Pass (Atlas PCF)
    rhi::Handle<rhi::Shader> resolveAtlasCs_{};
    rhi::Handle<rhi::BindingLayout> resolveAtlasBL_{};
    rhi::Handle<rhi::PipelineLayout> resolveAtlasPL_{};
    rhi::Handle<rhi::Pipeline> resolveAtlasPipeline_{};

    // Resolve Pass (Hardware RayQuery)
    rhi::Handle<rhi::Shader> resolveRtCs_{};
    rhi::Handle<rhi::BindingLayout> resolveRtBL_{};
    rhi::Handle<rhi::PipelineLayout> resolveRtPL_{};
    rhi::Handle<rhi::Pipeline> resolveRtPipeline_{};
};

}  // namespace renderer::passes
