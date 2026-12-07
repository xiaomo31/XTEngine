#pragma once

#include <cstdint>
#include <span>

#include "engine/renderer/passes/gpu_driven_culler.h"
#include "engine/renderer/scene/fps_camera.h"
#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct alignas(16) VelocityUniformBlock {
    scene::Mat4 currJitteredVP{};
    scene::Mat4 currUnjitteredVP{};
    scene::Mat4 prevUnjitteredVP{};
    float params[4] = {0.0f, 0.0f, 0.0f, 0.0f};  // x = hasPrevVertices (1.0 if skinned prev VB valid)
};
static_assert(sizeof(VelocityUniformBlock) == 208, "VelocityUniformBlock must match GLSL std140");

// M14：逐像素屏幕空间动态运动矢量通道（RG16Float）
// 复用 DepthPrepass 深度（只读 LessEqual，零过绘），同时捕获相机运动与 GPU 骨骼蒙皮/刚体动画形变速度。
class VelocityPass {
public:
    VelocityPass() = default;
    ~VelocityPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device,
                                         rhi::Format depthFormat = rhi::Format::D32Float);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    [[nodiscard]] rhi::Result RecordVelocityPass(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> velocityUbo, rhi::Handle<rhi::Buffer> instanceBuffer,
        rhi::Handle<rhi::Buffer> currVertexBuffer, rhi::Handle<rhi::Buffer> prevVertexBuffer,
        rhi::Handle<rhi::Buffer> indexBuffer, rhi::Handle<rhi::TextureView> velocityTargetView,
        rhi::Handle<rhi::TextureView> depthView, uint32_t width, uint32_t height,
        std::span<const gpu_driven::GpuInstanceInput> instances,
        std::span<const uint8_t> instanceIsTransparent, bool gltfLoaded,
        uint32_t proceduralIndexCount) const;

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    rhi::Handle<rhi::Shader> velVs_{};
    rhi::Handle<rhi::Shader> velFs_{};
    rhi::Handle<rhi::BindingLayout> velBL_{};
    rhi::Handle<rhi::PipelineLayout> velPL_{};
    rhi::Handle<rhi::Pipeline> velPipeline_{};
};

}  // namespace renderer::passes
