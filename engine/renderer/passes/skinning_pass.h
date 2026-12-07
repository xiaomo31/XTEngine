#pragma once

#include <cstdint>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

// M13：GPU Compute 骨骼蒙皮与层级变形通道（engine/shaders/skinning.comp）
// 将静态绑定姿态顶点按骨骼矩阵调色板线性混合蒙皮（LBS），直接输出至 sceneVertexBuffer
// 与 blasPositionBuffer，驱动 DepthPrepass / Opaque / CSM / Meshlet / 动态 BLAS 实时跟随变形。
class SkinningPass {
public:
    SkinningPass() = default;
    ~SkinningPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    [[nodiscard]] rhi::Result RecordSkinning(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> restVertexBuf, rhi::Handle<rhi::Buffer> skinInputBuf,
        rhi::Handle<rhi::Buffer> bonePaletteBuf, rhi::Handle<rhi::Buffer> normParamBuf,
        rhi::Handle<rhi::Buffer> outSceneVertexBuf, rhi::Handle<rhi::Buffer> outBlasPosBuf,
        uint32_t vertexCount, uint32_t boneCount, bool writeBlasPositions) const;

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;

    rhi::Handle<rhi::Shader> skinCs_{};
    rhi::Handle<rhi::BindingLayout> skinBL_{};
    rhi::Handle<rhi::PipelineLayout> skinPL_{};
    rhi::Handle<rhi::Pipeline> skinPipeline_{};
};

}  // namespace renderer::passes
