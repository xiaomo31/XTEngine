#include "engine/renderer/passes/velocity_pass.h"

#include <array>

#include "engine/renderer/assets/meshlet_builder.h"
#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

VelocityPass::~VelocityPass() { Shutdown(); }

rhi::Result VelocityPass::Initialize(rhi::Device& device, rhi::Format depthFormat) {
    Shutdown();
    device_ = &device;

    const auto lang = device.GetCaps().shaderLanguage;
    rhi::Result r = device.CreateShader(
        {rhi::ShaderStage::Vertex, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kVelocityVertSpv), "main", "VelocityVS"},
        velVs_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kVelocityFragSpv), "main", "VelocityFS"},
        velFs_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::BindingLayoutItem, 2> items{{
        {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
        {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
    }};
    r = device.CreateBindingLayout({items, "VelocityPassBL"}, velBL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{velBL_};
    r = device.CreatePipelineLayout({ls, 0, "VelocityPassPL"}, velPL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    // 绑定 0 = 当前帧 SceneVertex（48B stride），绑定 1 = 上一帧 SceneVertex（48B stride）
    std::array<rhi::VertexBinding, 2> vbs{{
        {0, sizeof(assets::SceneVertex), false, 1},
        {1, sizeof(assets::SceneVertex), false, 1},
    }};
    std::array<rhi::VertexAttribute, 2> vas{{
        {0, 0, rhi::Format::RGB32Float, 0},
        {1, 1, rhi::Format::RGB32Float, 0},
    }};
    std::array<rhi::Format, 1> colorFmts{rhi::Format::RG16Float};

    rhi::PipelineDesc pso{};
    pso.type = rhi::PipelineType::Graphics;
    pso.vertexShader = velVs_;
    pso.fragmentShader = velFs_;
    pso.layout = velPL_;
    pso.vertexInput = {vbs, vas};
    pso.rasterizer.cullMode = rhi::CullMode::None;  // 兼容单面与双面材质，依赖已填充深度缓冲
    pso.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
    pso.depthStencil.depthTest = true;
    pso.depthStencil.depthWrite = false;
    pso.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
    pso.depthFormat = depthFormat;
    pso.renderTargetFormats = colorFmts;
    pso.debugName = "VelocityPassPSO";
    r = device.CreatePipeline(pso, velPipeline_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    supported_ = true;
    return rhi::Result::Success();
}

void VelocityPass::Shutdown() {
    if (!device_) return;
    auto destroy = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroy(velPipeline_);
    destroy(velPL_);
    destroy(velBL_);
    destroy(velFs_);
    destroy(velVs_);
    supported_ = false;
    device_ = nullptr;
}

rhi::Result VelocityPass::RecordVelocityPass(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> velocityUbo, rhi::Handle<rhi::Buffer> instanceBuffer,
    rhi::Handle<rhi::Buffer> currVertexBuffer, rhi::Handle<rhi::Buffer> prevVertexBuffer,
    rhi::Handle<rhi::Buffer> indexBuffer, rhi::Handle<rhi::TextureView> velocityTargetView,
    rhi::Handle<rhi::TextureView> depthView, uint32_t width, uint32_t height,
    std::span<const gpu_driven::GpuInstanceInput> instances,
    std::span<const uint8_t> instanceIsTransparent, bool gltfLoaded,
    uint32_t proceduralIndexCount) const {
    if (!supported_ || !velocityTargetView.IsValid() || !depthView.IsValid()) {
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 2> items{};
    items[0].binding = 0;
    items[0].buffer = velocityUbo;
    items[1].binding = 1;
    items[1].buffer = instanceBuffer;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {velBL_, items, "VelocityPassSet0"}, {rhi::ShaderStageFlags::Vertex, 0, true}, set);
    if (!r.ok()) return r;

    rhi::RenderPassAttachment colorAtt{};
    colorAtt.view = velocityTargetView;
    colorAtt.loadOp = rhi::LoadOp::Clear;
    colorAtt.storeOp = rhi::StoreOp::Store;
    colorAtt.clear.kind = rhi::ClearValue::Kind::Color;
    colorAtt.clear.color = {0.0f, 0.0f, 0.0f, 0.0f};
    std::array<rhi::RenderPassAttachment, 1> colors{colorAtt};

    rhi::RenderPassAttachment depthAtt{};
    depthAtt.view = depthView;
    depthAtt.loadOp = rhi::LoadOp::Load;
    depthAtt.storeOp = rhi::StoreOp::Store;
    depthAtt.readOnly = true;

    rhi::RenderPassDesc rp{};
    rp.colorAttachments = colors;
    rp.depthStencil = depthAtt;
    rp.hasDepthStencil = true;
    rp.renderArea = {0, 0, width, height};
    rp.debugName = "VelocityPass";

    const rhi::Handle<rhi::Buffer> prevVb =
        prevVertexBuffer.IsValid() ? prevVertexBuffer : currVertexBuffer;

    cmd.BeginRenderPass(rp);
    cmd.SetPipeline(velPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetVertexBuffer(0, currVertexBuffer, 0);
    cmd.SetVertexBuffer(1, prevVb, 0);
    cmd.SetIndexBuffer(indexBuffer, 0, rhi::IndexFormat::UInt32);

    if (gltfLoaded) {
        for (size_t i = 0; i < instances.size(); ++i) {
            if (i < instanceIsTransparent.size() && instanceIsTransparent[i] != 0u) {
                continue;
            }
            const auto& inst = instances[i];
            if (inst.indexCount == 0u) continue;
            cmd.DrawIndexed(inst.indexCount, 1u, inst.firstIndex, inst.vertexOffset,
                            inst.firstInstance);
        }
    } else if (!instances.empty() && proceduralIndexCount > 0u) {
        cmd.DrawIndexed(proceduralIndexCount, static_cast<uint32_t>(instances.size()), 0u, 0, 0u);
    }
    cmd.EndRenderPass();
    return rhi::Result::Success();
}

}  // namespace renderer::passes
