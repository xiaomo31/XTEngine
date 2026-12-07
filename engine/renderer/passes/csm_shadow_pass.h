#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "engine/renderer/passes/gpu_driven_culler.h"
#include "engine/renderer/scene/fps_camera.h"
#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct alignas(16) CsmUniformBlock {
    scene::Mat4 lightViewProj[3]{};
    float splitDepths[4] = {6.0f, 18.0f, 48.0f, 48.0f};   // x,y,z=splits, w=maxShadowDist
    float shadowParams[4] = {1.0f / 1024.0f, 0.0012f, 0.035f, 1.75f};  // invMap, depthBias, normalBias, pcfRadius
};
static_assert(sizeof(CsmUniformBlock) == 224, "CsmUniformBlock must match std140 layout");

// M12：3 级级联阴影贴图（CSM）通道：
//   1. RenderCascades：在 3 张 1024x1024 D32Float 阴影贴图上渲染全部投射阴影几何体（带纹素对齐防抖动）
//   2. ResolveShadowAo：Compute 通道按线性深度选级、边界 10% 平滑过渡与 9-tap IGN 旋转 PCF 滤波，
//      直接输出至标准 ShadowAO（r=sunVis, g=1.0），与 GTAO/PBR/DebugView 无缝衔接，且不依赖光追硬件。
class CsmShadowPass {
public:
    static constexpr uint32_t kCascadeCount = 3;
    static constexpr uint32_t kDefaultMapSize = 1024;

    CsmShadowPass() = default;
    ~CsmShadowPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device,
                                         uint32_t mapSize = kDefaultMapSize);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    uint32_t GetMapSize() const noexcept { return mapSize_; }

    rhi::Handle<rhi::Texture> GetCascadeTexture(uint32_t idx) const noexcept {
        return cascades_[idx % kCascadeCount].texture;
    }
    rhi::Handle<rhi::TextureView> GetCascadeView(uint32_t idx) const noexcept {
        return cascades_[idx % kCascadeCount].view;
    }

    // 计算当前相机视锥的 3 级实用分割（lambda=0.65）与纹素对齐正交光照矩阵
    CsmUniformBlock ComputeUniforms(const scene::FpsCamera& camera, float aspect,
                                    const float lightDir[3], float maxShadowDist = 48.0f,
                                    float pcfRadiusTexels = 1.75f) const noexcept;

    // 录制 3 级阴影贴图深度渲染（要求 3 张纹理均处于 DepthWrite）
    [[nodiscard]] rhi::Result RecordCascadeDepths(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> csmUbo, rhi::Handle<rhi::Buffer> instanceBuf,
        rhi::Handle<rhi::Buffer> vertexBuf, rhi::Handle<rhi::Buffer> indexBuf,
        std::span<const gpu_driven::GpuInstanceInput> instances,
        std::span<const uint8_t> instanceIsTransparent) const;

    // 录制 Compute 9-tap 旋转 PCF 级联阴影解析，输出 rgba8 ShadowAO
    [[nodiscard]] rhi::Result RecordResolve(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> csmUbo,
        rhi::Handle<rhi::TextureView> sceneDepthView,
        rhi::Handle<rhi::TextureView> outShadowAoView,
        uint32_t width, uint32_t height) const;

private:
    struct CascadeTarget {
        rhi::Handle<rhi::Texture> texture{};
        rhi::Handle<rhi::TextureView> view{};
    };

    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    uint32_t mapSize_ = kDefaultMapSize;

    std::array<CascadeTarget, kCascadeCount> cascades_{};
    rhi::Handle<rhi::Sampler> clampSampler_{};

    rhi::Handle<rhi::Shader> depthVs_{};
    rhi::Handle<rhi::BindingLayout> depthBL_{};
    rhi::Handle<rhi::PipelineLayout> depthPL_{};
    rhi::Handle<rhi::Pipeline> depthPipeline_{};

    rhi::Handle<rhi::Shader> resolveCs_{};
    rhi::Handle<rhi::BindingLayout> resolveBL_{};
    rhi::Handle<rhi::PipelineLayout> resolvePL_{};
    rhi::Handle<rhi::Pipeline> resolvePipeline_{};
};

}  // namespace renderer::passes
