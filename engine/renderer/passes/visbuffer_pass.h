#pragma once

#include <cstdint>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct alignas(16) VisBufferShadeUniformBlock {
    uint32_t lodRanges[3][4] = {};    // [lod]: [indexCount, firstIndex, vertexOffset, pad]
    uint32_t screenAndFlags[4] = {};  // [width, height, lodEnabled, surfaceMrtEnabled]
};
static_assert(sizeof(VisBufferShadeUniformBlock) == 64,
              "VisBufferShadeUniformBlock must match std140 layout");

struct VisBufferShadeDesc {
    rhi::Handle<rhi::Buffer> cameraUbo;
    rhi::Handle<rhi::Buffer> instanceBuffer;
    rhi::Handle<rhi::Buffer> vertexBuffer;
    rhi::Handle<rhi::Buffer> indexBuffer;
    rhi::Handle<rhi::Buffer> shadeUbo;
    rhi::Handle<rhi::TextureView> visBufferView;
    rhi::Handle<rhi::TextureView> sceneDepthView;
    rhi::Handle<rhi::TextureView> shadowAoView;
    rhi::Handle<rhi::Sampler> linearSampler;
    rhi::Handle<rhi::TextureView> hdrOutView;
    rhi::Handle<rhi::TextureView> surfaceOutView;  // optional (fallback 1x1 dummy used if invalid)
    rhi::Handle<rhi::BindlessHeap> bindlessHeap;
    uint32_t width = 0;
    uint32_t height = 0;
};

// M21：Nanite 同源 Visibility Buffer 渲染通道
// - Write 阶段：单次几何光栅化同时写入 D32Float 深度与 64-bit RG32Uint Visibility Buffer
//   (vis.r = instanceIndex + 1, vis.g = primitiveID | (lodLevel << 30))，彻底消除不透明二次几何遍与像素 Overdraw。
// - Shade 阶段：8x8 Compute 按像素解析透视校正重心坐标与屏幕偏导数 (dUv/dx, dUv/dy)，
//   使用 textureGrad 完成零 Quad 过绘的完整 Bindless PBR + IBL + TBN + 多光源 + 阴影 + Surface MRT 着色。
class VisibilityBufferPass {
public:
    VisibilityBufferPass() = default;
    ~VisibilityBufferPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device,
                                         rhi::Handle<rhi::BindingLayout> frameSet0Layout,
                                         rhi::Handle<rhi::BindingLayout> bindlessFragLayout,
                                         rhi::Format depthFormat);

    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    rhi::Handle<rhi::Pipeline> GetWriteOpaquePipeline() const noexcept {
        return writeOpaquePso_;
    }
    rhi::Handle<rhi::Pipeline> GetWriteOpaqueDoubleSidedPipeline() const noexcept {
        return writeOpaqueDsPso_;
    }
    rhi::Handle<rhi::Pipeline> GetWriteAlphaMaskPipeline() const noexcept {
        return writeAlphaMaskPso_;
    }
    rhi::Handle<rhi::Pipeline> GetWriteAlphaMaskDoubleSidedPipeline() const noexcept {
        return writeAlphaMaskDsPso_;
    }

    rhi::Handle<rhi::Texture> GetDummySurfaceTexture() const noexcept { return dummySurfaceTex_; }

    [[nodiscard]] rhi::Result RecordShadePass(rhi::CommandList& cmd,
                                              rhi::DescriptorCache& descriptorCache,
                                              const VisBufferShadeDesc& desc) const;

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;

    rhi::Handle<rhi::Shader> writeVs_{};
    rhi::Handle<rhi::Shader> writeFs_{};
    rhi::Handle<rhi::Shader> writeAlphaMaskFs_{};
    rhi::Handle<rhi::PipelineLayout> writeOpaquePL_{};
    rhi::Handle<rhi::PipelineLayout> writeAlphaMaskPL_{};
    rhi::Handle<rhi::Pipeline> writeOpaquePso_{};
    rhi::Handle<rhi::Pipeline> writeOpaqueDsPso_{};
    rhi::Handle<rhi::Pipeline> writeAlphaMaskPso_{};
    rhi::Handle<rhi::Pipeline> writeAlphaMaskDsPso_{};

    rhi::Handle<rhi::Shader> shadeCs_{};
    rhi::Handle<rhi::BindingLayout> shadeSet0BL_{};
    rhi::Handle<rhi::BindingLayout> bindlessCompBL_{};
    rhi::Handle<rhi::PipelineLayout> shadePL_{};
    rhi::Handle<rhi::Pipeline> shadePso_{};

    rhi::Handle<rhi::Texture> dummySurfaceTex_{};
    rhi::Handle<rhi::TextureView> dummySurfaceView_{};
};

}  // namespace renderer::passes
