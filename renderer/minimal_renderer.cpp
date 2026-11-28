#include "minimal_renderer.h"

#include <array>
#include <cstring>

namespace renderer {

namespace {

// 合法 SPIR-V 1.0 顶点着色器：
// layout(location = 0) in vec3 inPos;
// layout(location = 1) in vec3 inColor;
// layout(location = 0) out vec3 outColor;
// void main() { gl_Position = vec4(inPos, 1.0); outColor = inColor; }
static constexpr uint32_t kTriangleVertSpv[] = {
    0x07230203u, 0x00010000u, 0x00080001u, 0x0000001Bu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0009000Fu, 0x00000000u,
    0x00000003u, 0x6E69616Du, 0x00000000u, 0x00000009u, 0x0000000Bu, 0x0000000Cu,
    0x0000000Eu, 0x00050048u, 0x00000007u, 0x00000000u, 0x0000000Bu, 0x00000000u,
    0x00030047u, 0x00000007u, 0x00000002u, 0x00040047u, 0x0000000Bu, 0x0000001Eu,
    0x00000000u, 0x00040047u, 0x0000000Cu, 0x0000001Eu, 0x00000001u, 0x00040047u,
    0x0000000Eu, 0x0000001Eu, 0x00000000u, 0x00020013u, 0x00000001u, 0x00030021u,
    0x00000002u, 0x00000001u, 0x00030016u, 0x00000004u, 0x00000020u, 0x00040017u,
    0x00000005u, 0x00000004u, 0x00000003u, 0x00040017u, 0x00000006u, 0x00000004u,
    0x00000004u, 0x0003001Eu, 0x00000007u, 0x00000006u, 0x00040020u, 0x00000008u,
    0x00000003u, 0x00000007u, 0x0004003Bu, 0x00000008u, 0x00000009u, 0x00000003u,
    0x00040020u, 0x0000000Au, 0x00000001u, 0x00000005u, 0x0004003Bu, 0x0000000Au,
    0x0000000Bu, 0x00000001u, 0x0004003Bu, 0x0000000Au, 0x0000000Cu, 0x00000001u,
    0x00040020u, 0x0000000Du, 0x00000003u, 0x00000005u, 0x0004003Bu, 0x0000000Du,
    0x0000000Eu, 0x00000003u, 0x00040015u, 0x0000000Fu, 0x00000020u, 0x00000001u,
    0x0004002Bu, 0x0000000Fu, 0x00000010u, 0x00000000u, 0x0004002Bu, 0x00000004u,
    0x00000011u, 0x3F800000u, 0x00040020u, 0x00000012u, 0x00000003u, 0x00000006u,
    0x00050036u, 0x00000001u, 0x00000003u, 0x00000000u, 0x00000002u, 0x000200F8u,
    0x00000013u, 0x0004003Du, 0x00000005u, 0x00000014u, 0x0000000Bu, 0x00050051u,
    0x00000004u, 0x00000015u, 0x00000014u, 0x00000000u, 0x00050051u, 0x00000004u,
    0x00000016u, 0x00000014u, 0x00000001u, 0x00050051u, 0x00000004u, 0x00000017u,
    0x00000014u, 0x00000002u, 0x00070050u, 0x00000006u, 0x00000018u, 0x00000015u,
    0x00000016u, 0x00000017u, 0x00000011u, 0x00050041u, 0x00000012u, 0x00000019u,
    0x00000009u, 0x00000010u, 0x0003003Eu, 0x00000019u, 0x00000018u, 0x0004003Du,
    0x00000005u, 0x0000001Au, 0x0000000Cu, 0x0003003Eu, 0x0000000Eu, 0x0000001Au,
    0x000100FDu, 0x00010038u,
};

// 合法 SPIR-V 1.0 片元着色器：
// layout(location = 0) in vec3 inColor;
// layout(location = 0) out vec4 outColor;
// void main() { outColor = vec4(inColor, 1.0); }
static constexpr uint32_t kTriangleFragSpv[] = {
    0x07230203u, 0x00010000u, 0x00080001u, 0x00000012u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0007000Fu, 0x00000004u,
    0x00000003u, 0x6E69616Du, 0x00000000u, 0x00000008u, 0x0000000Au, 0x00030010u,
    0x00000003u, 0x00000007u, 0x00040047u, 0x00000008u, 0x0000001Eu, 0x00000000u,
    0x00040047u, 0x0000000Au, 0x0000001Eu, 0x00000000u, 0x00020013u, 0x00000001u,
    0x00030021u, 0x00000002u, 0x00000001u, 0x00030016u, 0x00000004u, 0x00000020u,
    0x00040017u, 0x00000005u, 0x00000004u, 0x00000003u, 0x00040017u, 0x00000006u,
    0x00000004u, 0x00000004u, 0x00040020u, 0x00000007u, 0x00000001u, 0x00000005u,
    0x0004003Bu, 0x00000007u, 0x00000008u, 0x00000001u, 0x00040020u, 0x00000009u,
    0x00000003u, 0x00000006u, 0x0004003Bu, 0x00000009u, 0x0000000Au, 0x00000003u,
    0x0004002Bu, 0x00000004u, 0x0000000Bu, 0x3F800000u, 0x00050036u, 0x00000001u,
    0x00000003u, 0x00000000u, 0x00000002u, 0x000200F8u, 0x0000000Cu, 0x0004003Du,
    0x00000005u, 0x0000000Du, 0x00000008u, 0x00050051u, 0x00000004u, 0x0000000Eu,
    0x0000000Du, 0x00000000u, 0x00050051u, 0x00000004u, 0x0000000Fu, 0x0000000Du,
    0x00000001u, 0x00050051u, 0x00000004u, 0x00000010u, 0x0000000Du, 0x00000002u,
    0x00070050u, 0x00000006u, 0x00000011u, 0x0000000Eu, 0x0000000Fu, 0x00000010u,
    0x0000000Bu, 0x0003003Eu, 0x0000000Au, 0x00000011u, 0x000100FDu, 0x00010038u,
};

// 合法 SPIR-V 1.0 Compute 着色器 (LocalSize 1x1x1)
static constexpr uint32_t kMinimalComputeSpv[] = {
    0x07230203u, 0x00010000u, 0x00080001u, 0x00000006u, 0x00000000u,
    0x00020011u, 0x00000001u,
    0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0005000Fu, 0x00000005u, 0x00000004u, 0x6E69616Du, 0x00000000u,
    0x00060010u, 0x00000004u, 0x00000011u, 1u, 1u, 1u,
    0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u,
    0x000200F8u, 0x00000005u,
    0x000100FDu,
    0x00010038u,
};

struct VertexPosColor {
    float x, y, z;
    float r, g, b;
};

}  // namespace

MinimalRenderer::MinimalRenderer(rhi::Device& device, rhi::Handle<rhi::SwapChain> swapChain)
    : device_(device), swapChain_(swapChain) {}

MinimalRenderer::~MinimalRenderer() {
    ShutdownResources();
}

rhi::Result MinimalRenderer::Initialize() {
    const rhi::Caps& caps = device_.GetCaps();
    useComputePath_ = caps.computeShader;

    // 1. 创建顶点缓冲（3 顶点 × 24B: pos.xyz + color.rgb）与常量缓冲
    rhi::BufferDesc vbDesc{};
    vbDesc.size = 3 * sizeof(VertexPosColor);
    vbDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    vbDesc.memory = rhi::MemoryType::GpuOnly;
    vbDesc.debugName = "TriangleVB";
    rhi::Result r = device_.CreateBuffer(vbDesc, vertexBuffer_);
    if (!r.ok()) return r;

    rhi::BufferDesc ubDesc{};
    ubDesc.size = 256;
    ubDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
    ubDesc.memory = rhi::MemoryType::GpuOnly;
    ubDesc.debugName = "FrameUBO";
    r = device_.CreateBuffer(ubDesc, uniformBuffer_);
    if (!r.ok()) return r;

    // 2. 创建采样纹理与采样器
    rhi::TextureDesc texDesc{};
    texDesc.type = rhi::TextureType::Texture2D;
    texDesc.format = rhi::Format::RGBA8Unorm;
    texDesc.extent = {64, 64, 1};
    texDesc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    texDesc.debugName = "AlbedoTex";
    r = device_.CreateTexture(texDesc, texture_);
    if (!r.ok()) return r;

    rhi::TextureViewDesc tvDesc{};
    tvDesc.texture = texture_;
    tvDesc.viewType = rhi::TextureViewType::Texture2D;
    tvDesc.debugName = "AlbedoTexView";
    r = device_.CreateTextureView(tvDesc, textureView_);
    if (!r.ok()) return r;

    rhi::SamplerDesc sampDesc{};
    sampDesc.debugName = "LinearSampler";
    r = device_.CreateSampler(sampDesc, sampler_);
    if (!r.ok()) return r;

    // 3. 创建真实 SPIR-V 顶点与片元着色器
    std::span<const std::byte> vsBytes(reinterpret_cast<const std::byte*>(kTriangleVertSpv),
                                       sizeof(kTriangleVertSpv));
    rhi::ShaderDesc vsDesc{};
    vsDesc.stage = rhi::ShaderStage::Vertex;
    vsDesc.language = caps.shaderLanguage;
    vsDesc.bytecode = vsBytes;
    vsDesc.entryPoint = "main";
    vsDesc.debugName = "TriangleVS";
    r = device_.CreateShader(vsDesc, vs_);
    if (!r.ok()) return r;

    std::span<const std::byte> fsBytes(reinterpret_cast<const std::byte*>(kTriangleFragSpv),
                                       sizeof(kTriangleFragSpv));
    rhi::ShaderDesc fsDesc{};
    fsDesc.stage = rhi::ShaderStage::Fragment;
    fsDesc.language = caps.shaderLanguage;
    fsDesc.bytecode = fsBytes;
    fsDesc.entryPoint = "main";
    fsDesc.debugName = "TriangleFS";
    r = device_.CreateShader(fsDesc, fs_);
    if (!r.ok()) return r;

    // 4. 创建 BindingLayout / PipelineLayout / BindingSet
    std::array<rhi::BindingLayoutItem, 3> layoutItems{};
    layoutItems[0] = {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::AllGraphics, false, {}};
    layoutItems[1] = {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}};
    layoutItems[2] = {2, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Fragment, false, {}};
    rhi::BindingLayoutDesc blDesc{layoutItems, "MinimalBL"};
    r = device_.CreateBindingLayout(blDesc, bindingLayout_);
    if (!r.ok()) return r;

    std::array<rhi::Handle<rhi::BindingLayout>, 1> setLayouts{bindingLayout_};
    rhi::PipelineLayoutDesc plDesc{setLayouts, 16, "MinimalPL"};
    r = device_.CreatePipelineLayout(plDesc, pipelineLayout_);
    if (!r.ok()) return r;

    std::array<rhi::BindingItem, 3> bindItems{};
    bindItems[0].binding = 0;
    bindItems[0].buffer = uniformBuffer_;
    bindItems[1].binding = 1;
    bindItems[1].textureView = textureView_;
    bindItems[2].binding = 2;
    bindItems[2].sampler = sampler_;
    rhi::BindingSetDesc bsDesc{bindingLayout_, bindItems, "MinimalBS"};
    r = device_.CreateBindingSet(bsDesc, bindingSet_);
    if (!r.ok()) return r;

    // 5. 创建图形管线（pos + color 双属性，CullMode::None 确保不同坐标约定均可见）
    rhi::SwapChain* sc = device_.GetSwapChain(swapChain_);
    if (!sc) return rhi::Result::Failure(rhi::ErrorCode::InvalidHandle, "Invalid SwapChain");
    std::array<rhi::Format, 1> rtFormats{sc->GetFormat()};
    std::array<rhi::VertexBinding, 1> vBindings{{{0, sizeof(VertexPosColor), false, 1}}};
    std::array<rhi::VertexAttribute, 2> vAttribs{{
        {0, 0, rhi::Format::RGB32Float, 0},
        {1, 0, rhi::Format::RGB32Float, 12},
    }};

    rhi::PipelineDesc gpDesc{};
    gpDesc.type = rhi::PipelineType::Graphics;
    gpDesc.vertexShader = vs_;
    gpDesc.fragmentShader = fs_;
    gpDesc.layout = pipelineLayout_;
    gpDesc.vertexInput = {vBindings, vAttribs};
    gpDesc.rasterizer.cullMode = rhi::CullMode::None;
    gpDesc.renderTargetFormats = rtFormats;
    gpDesc.debugName = "TriangleGraphicsPSO";
    r = device_.CreatePipeline(gpDesc, graphicsPipeline_);
    if (!r.ok()) return r;

    // 6. 若支持 Compute，创建 Compute 管线；否则走 Fragment 回退（T-07）
    if (useComputePath_) {
        std::span<const std::byte> csBytes(reinterpret_cast<const std::byte*>(kMinimalComputeSpv),
                                           sizeof(kMinimalComputeSpv));
        rhi::ShaderDesc csDesc{};
        csDesc.stage = rhi::ShaderStage::Compute;
        csDesc.language = caps.shaderLanguage;
        csDesc.bytecode = csBytes;
        csDesc.entryPoint = "main";
        csDesc.debugName = "MinimalCS";
        r = device_.CreateShader(csDesc, cs_);
        if (!r.ok()) return r;

        rhi::PipelineDesc cpDesc{};
        cpDesc.type = rhi::PipelineType::Compute;
        cpDesc.computeShader = cs_;
        cpDesc.layout = pipelineLayout_;
        cpDesc.debugName = "MinimalComputePSO";
        r = device_.CreatePipeline(cpDesc, computePipeline_);
        if (!r.ok()) return r;
    }

    // 7. 预分配帧槽命令列表（5.4 帧模型）
    uint32_t slots = std::min<uint32_t>(sc->GetImageCount(), caps.maxFramesInFlight);
    frameCmdLists_.resize(slots);
    frameTokens_.resize(slots);
    for (uint32_t i = 0; i < slots; ++i) {
        rhi::CommandListDesc clDesc{};
        clDesc.queueType = rhi::QueueType::Graphics;
        clDesc.automaticBarriers = rhi::AutomaticBarrierMode::Inherit;
        clDesc.debugName = "FrameCmdList";
        r = device_.CreateCommandList(clDesc, frameCmdLists_[i]);
        if (!r.ok()) return r;
    }

    // 8. 上传 RGB 彩色三角形顶点数据（红/绿/蓝三顶点）
    const VertexPosColor verts[3] = {
        { 0.0f,  0.55f, 0.0f,  1.0f, 0.15f, 0.15f},
        {-0.55f, -0.50f, 0.0f, 0.15f, 1.0f, 0.25f},
        { 0.55f, -0.50f, 0.0f, 0.15f, 0.35f, 1.0f},
    };
    std::span<const std::byte> vbBytes(reinterpret_cast<const std::byte*>(verts), sizeof(verts));
    rhi::UploadBufferDesc ubUp{vertexBuffer_, 0, sizeof(verts)};
    r = device_.GetUploadManager()->UploadBuffer(ubUp, vbBytes);
    return r;
}

rhi::Result MinimalRenderer::RenderFrame(uint64_t frameIndex) {
    rhi::SwapChain* sc = device_.GetSwapChain(swapChain_);
    rhi::Queue* gfxQueue = device_.GetQueue(rhi::QueueType::Graphics);
    if (!sc || !gfxQueue) return rhi::Result::Failure(rhi::ErrorCode::InvalidState);

    uint32_t slot = static_cast<uint32_t>(frameIndex % frameCmdLists_.size());
    if (frameTokens_[slot].IsValid()) {
        rhi::Result wr = device_.WaitForToken(frameTokens_[slot], 1000000000ull);
        if (!wr.ok()) return wr;
    }

    rhi::CommandList* cl = device_.GetCommandList(frameCmdLists_[slot]);
    rhi::Result r = cl->Reset();
    if (!r.ok()) return r;

    rhi::AcquireResult acq{};
    r = sc->AcquireNextImage(acq, 1000000000ull);
    if (r.code == rhi::ErrorCode::SwapChainOutOfDate || r.code == rhi::ErrorCode::Timeout ||
        r.code == rhi::ErrorCode::NotReady) {
        return r;
    }
    if (!r.ok()) return r;

    r = cl->Begin();
    if (!r.ok()) return r;

    r = device_.GetUploadManager()->Flush(*cl);
    if (!r.ok()) return r;

    if (useComputePath_) {
        cl->SetPipeline(computePipeline_);
        cl->Dispatch(1, 1, 1);
    }

    rhi::RenderPassAttachment colorAtt{};
    colorAtt.view = sc->GetImageView(acq.imageIndex);
    colorAtt.loadOp = rhi::LoadOp::Clear;
    colorAtt.storeOp = rhi::StoreOp::Store;
    colorAtt.clear.kind = rhi::ClearValue::Kind::Color;
    colorAtt.clear.color = {0.08f, 0.10f, 0.16f, 1.0f};
    std::array<rhi::RenderPassAttachment, 1> colors{colorAtt};
    rhi::RenderPassDesc rpDesc{};
    rpDesc.colorAttachments = colors;
    rpDesc.debugName = "MainPass";

    cl->BeginRenderPass(rpDesc);
    cl->SetPipeline(graphicsPipeline_);
    cl->SetBindingSet(0, bindingSet_);
    cl->SetVertexBuffer(0, vertexBuffer_, 0);
    cl->Draw(3, 1, 0, 0);
    cl->EndRenderPass();

    cl->PrepareForPresent(swapChain_, acq.imageIndex);
    r = cl->End();
    if (!r.ok()) return r;

    std::array<rhi::CommandList*, 1> lists{cl};
    std::array<rhi::SubmissionToken, 1> waits{acq.imageReady};
    rhi::SubmitDesc subDesc{lists, waits, "MinimalFrame"};
    r = gfxQueue->Submit(subDesc, &frameTokens_[slot]);
    if (!r.ok()) return r;

    r = sc->Present(*gfxQueue, acq.imageIndex, frameTokens_[slot]);
    if (!r.ok()) return r;

    device_.CollectGarbage();
    return rhi::Result::Success();
}

void MinimalRenderer::ShutdownResources() {
    for (auto& h : frameCmdLists_) {
        if (h.IsValid()) {
            (void)device_.Destroy(h);
            h = {};
        }
    }
    frameCmdLists_.clear();
    if (bindingSet_.IsValid()) { (void)device_.Destroy(bindingSet_); bindingSet_ = {}; }
    if (graphicsPipeline_.IsValid()) { (void)device_.Destroy(graphicsPipeline_); graphicsPipeline_ = {}; }
    if (computePipeline_.IsValid()) { (void)device_.Destroy(computePipeline_); computePipeline_ = {}; }
    if (pipelineLayout_.IsValid()) { (void)device_.Destroy(pipelineLayout_); pipelineLayout_ = {}; }
    if (bindingLayout_.IsValid()) { (void)device_.Destroy(bindingLayout_); bindingLayout_ = {}; }
    if (vs_.IsValid()) { (void)device_.Destroy(vs_); vs_ = {}; }
    if (fs_.IsValid()) { (void)device_.Destroy(fs_); fs_ = {}; }
    if (cs_.IsValid()) { (void)device_.Destroy(cs_); cs_ = {}; }
    if (sampler_.IsValid()) { (void)device_.Destroy(sampler_); sampler_ = {}; }
    if (textureView_.IsValid()) { (void)device_.Destroy(textureView_); textureView_ = {}; }
    if (texture_.IsValid()) { (void)device_.Destroy(texture_); texture_ = {}; }
    if (uniformBuffer_.IsValid()) { (void)device_.Destroy(uniformBuffer_); uniformBuffer_ = {}; }
    if (vertexBuffer_.IsValid()) { (void)device_.Destroy(vertexBuffer_); vertexBuffer_ = {}; }
}

}  // namespace renderer
