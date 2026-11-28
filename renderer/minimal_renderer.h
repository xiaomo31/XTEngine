#pragma once

#include <cstdint>
#include <vector>

#include "rhi/api/rhi.h"

namespace renderer {

// M2 最小绘制闭环（5.11）：严格仅依赖 rhi/api 与 rhi/core，零原生类型，帧内零 WaitIdle
class MinimalRenderer {
public:
    MinimalRenderer(rhi::Device& device, rhi::Handle<rhi::SwapChain> swapChain);
    ~MinimalRenderer();

    [[nodiscard]] rhi::Result Initialize();
    [[nodiscard]] rhi::Result RenderFrame(uint64_t frameIndex);
    void ShutdownResources();

    // 能力驱动路径选择（T-07）：Compute 可用走 Compute，否则走 Fragment 回退
    bool UsedComputePath() const { return useComputePath_; }

private:
    rhi::Device& device_;
    rhi::Handle<rhi::SwapChain> swapChain_;
    bool useComputePath_ = false;

    rhi::Handle<rhi::Buffer> vertexBuffer_;
    rhi::Handle<rhi::Buffer> uniformBuffer_;
    rhi::Handle<rhi::Texture> texture_;
    rhi::Handle<rhi::TextureView> textureView_;
    rhi::Handle<rhi::Sampler> sampler_;
    rhi::Handle<rhi::Shader> vs_;
    rhi::Handle<rhi::Shader> fs_;
    rhi::Handle<rhi::Shader> cs_;
    rhi::Handle<rhi::BindingLayout> bindingLayout_;
    rhi::Handle<rhi::PipelineLayout> pipelineLayout_;
    rhi::Handle<rhi::Pipeline> graphicsPipeline_;
    rhi::Handle<rhi::Pipeline> computePipeline_;
    rhi::Handle<rhi::BindingSet> bindingSet_;
    std::vector<rhi::Handle<rhi::CommandList>> frameCmdLists_;
    std::vector<rhi::SubmissionToken> frameTokens_;
};

}  // namespace renderer
