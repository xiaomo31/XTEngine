#include "engine/renderer/passes/decal_pass.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

rhi::Result DecalPass::Initialize(rhi::Device& device, rhi::Format hdrFormat) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();

    // Unit OBB cube [-0.5, 0.5]^3 (8 vertices, 36 CCW outward indices)
    static constexpr float kCubeVerts[24] = {
        -0.5f, -0.5f, -0.5f,
         0.5f, -0.5f, -0.5f,
         0.5f,  0.5f, -0.5f,
        -0.5f,  0.5f, -0.5f,
        -0.5f, -0.5f,  0.5f,
         0.5f, -0.5f,  0.5f,
         0.5f,  0.5f,  0.5f,
        -0.5f,  0.5f,  0.5f,
    };
    static constexpr uint16_t kCubeIndices[36] = {
        // -Z
        0, 2, 1, 0, 3, 2,
        // +Z
        4, 5, 6, 4, 6, 7,
        // -X
        0, 4, 7, 0, 7, 3,
        // +X
        1, 2, 6, 1, 6, 5,
        // -Y
        0, 1, 5, 0, 5, 4,
        // +Y
        3, 7, 6, 3, 6, 2,
    };

    rhi::BufferDesc vbd{};
    vbd.size = sizeof(kCubeVerts);
    vbd.usage = rhi::BufferUsage::Vertex;
    vbd.memory = rhi::MemoryType::Upload;
    vbd.debugName = "DecalUnitCubeVB";
    rhi::Result r = device.CreateBuffer(vbd, cubeVb_);
    if (!r.ok()) { Shutdown(); return r; }
    void* mapped = nullptr;
    r = device.MapBuffer(cubeVb_, &mapped);
    if (!r.ok()) { Shutdown(); return r; }
    std::memcpy(mapped, kCubeVerts, sizeof(kCubeVerts));
    device.UnmapBuffer(cubeVb_);

    rhi::BufferDesc ibd{};
    ibd.size = sizeof(kCubeIndices);
    ibd.usage = rhi::BufferUsage::Index;
    ibd.memory = rhi::MemoryType::Upload;
    ibd.debugName = "DecalUnitCubeIB";
    r = device.CreateBuffer(ibd, cubeIb_);
    if (!r.ok()) { Shutdown(); return r; }
    mapped = nullptr;
    r = device.MapBuffer(cubeIb_, &mapped);
    if (!r.ok()) { Shutdown(); return r; }
    std::memcpy(mapped, kCubeIndices, sizeof(kCubeIndices));
    device.UnmapBuffer(cubeIb_);

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.addressW = rhi::AddressMode::ClampToEdge;
    sd.debugName = "DecalDepthClampNearest";
    r = device.CreateSampler(sd, clampNearestSampler_);
    if (!r.ok()) { Shutdown(); return r; }

    r = device.CreateShader(
        {rhi::ShaderStage::Vertex, caps.shaderLanguage,
         compiled_shaders::SpvBytes(compiled_shaders::kDecalProjectVertSpv), "main",
         "DecalProjectVS"},
        vs_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, caps.shaderLanguage,
         compiled_shaders::SpvBytes(compiled_shaders::kDecalProjectFragSpv), "main",
         "DecalProjectFS"},
        fs_);
    if (!r.ok()) { Shutdown(); return r; }

    const rhi::ShaderStageFlags vsFs =
        rhi::ShaderStageFlags::Vertex | rhi::ShaderStageFlags::Fragment;
    std::array<rhi::BindingLayoutItem, 5> items{{
        {0, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
        {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, vsFs, false, {}},
        {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {4, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Fragment, false, {}},
    }};
    r = device.CreateBindingLayout({items, "DecalProjectBL"}, bl_);
    if (!r.ok()) { Shutdown(); return r; }
    std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{bl_};
    r = device.CreatePipelineLayout({lays, 0, "DecalProjectPL"}, pl_);
    if (!r.ok()) { Shutdown(); return r; }

    std::array<rhi::VertexBinding, 1> vbs{{{0, 12u, false, 1}}};
    std::array<rhi::VertexAttribute, 1> vas{{{0, 0, rhi::Format::RGB32Float, 0}}};
    std::array<rhi::Format, 1> colorFmts{hdrFormat};

    rhi::BlendTargetState alphaBlend{};
    alphaBlend.blendEnable = true;
    alphaBlend.srcColor = rhi::BlendFactor::SrcAlpha;
    alphaBlend.dstColor = rhi::BlendFactor::OneMinusSrcAlpha;
    alphaBlend.colorOp = rhi::BlendOp::Add;
    alphaBlend.srcAlpha = rhi::BlendFactor::One;
    alphaBlend.dstAlpha = rhi::BlendFactor::OneMinusSrcAlpha;
    alphaBlend.alphaOp = rhi::BlendOp::Add;
    alphaBlend.writeMask = 0x0Fu;
    std::array<rhi::BlendTargetState, 1> blendTargets{alphaBlend};

    rhi::PipelineDesc pd{};
    pd.type = rhi::PipelineType::Graphics;
    pd.vertexShader = vs_;
    pd.fragmentShader = fs_;
    pd.layout = pl_;
    pd.vertexInput = {vbs, vas};
    pd.topology = rhi::PrimitiveTopology::TriangleList;
    // Front-face culling renders back faces so decals never clip when camera enters OBB volume!
    pd.rasterizer.cullMode = rhi::CullMode::Front;
    pd.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
    pd.depthStencil.depthTest = false;
    pd.depthStencil.depthWrite = false;
    pd.blend.targets = blendTargets;
    pd.renderTargetFormats = colorFmts;
    pd.depthFormat = rhi::Format::Undefined;
    pd.debugName = "DecalProjectPSO";
    r = device.CreatePipeline(pd, pso_);
    if (!r.ok()) { Shutdown(); return r; }

    supported_ = true;
    return rhi::Result::Success();
}

void DecalPass::Shutdown() {
    if (!device_) return;
    auto destroyH = [&](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(pso_);
    destroyH(pl_);
    destroyH(bl_);
    destroyH(fs_);
    destroyH(vs_);
    destroyH(clampNearestSampler_);
    destroyH(cubeIb_);
    destroyH(cubeVb_);
    supported_ = false;
    device_ = nullptr;
}

rhi::Result DecalPass::RecordDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                  rhi::Handle<rhi::Buffer> cameraUbo,
                                  rhi::Handle<rhi::Buffer> decalUbo,
                                  rhi::Handle<rhi::Buffer> decalBuf,
                                  uint32_t decalCount,
                                  rhi::Handle<rhi::TextureView> sceneDepthCopyView,
                                  uint32_t viewportWidth, uint32_t viewportHeight) {
    if (!supported_ || decalCount == 0u || !sceneDepthCopyView.IsValid()) {
        return rhi::Result::Success();
    }
    const uint32_t clampedCount = std::min(decalCount, kMaxDecals);

    rhi::Viewport vp{};
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(std::max(1u, viewportWidth));
    vp.height = static_cast<float>(std::max(1u, viewportHeight));
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    cl.SetViewport(vp);

    rhi::Rect sc{};
    sc.x = 0;
    sc.y = 0;
    sc.width = std::max(1u, viewportWidth);
    sc.height = std::max(1u, viewportHeight);
    cl.SetScissor(sc);

    std::array<rhi::BindingItem, 5> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = decalUbo;
    items[1].size = sizeof(DecalUniformBlock);
    items[2].binding = 2;
    items[2].buffer = decalBuf;
    items[2].size = uint64_t{clampedCount} * sizeof(DecalInstanceGpu);
    items[3].binding = 3;
    items[3].textureView = sceneDepthCopyView;
    items[4].binding = 4;
    items[4].sampler = clampNearestSampler_;

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::Result r = descCache.AcquireStageSplitSet(
        {bl_, items, "DecalProjectBS"},
        {rhi::ShaderStageFlags::Vertex | rhi::ShaderStageFlags::Fragment, 0, true}, bs);
    if (!r.ok()) return r;

    cl.SetPipeline(pso_);
    cl.SetBindingSet(0, bs);
    cl.SetVertexBuffer(0u, cubeVb_, 0u);
    cl.SetIndexBuffer(cubeIb_, 0u, rhi::IndexFormat::UInt16);
    cl.DrawIndexed(36u, clampedCount, 0u, 0, 0u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
