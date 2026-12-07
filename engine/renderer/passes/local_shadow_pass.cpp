#include "engine/renderer/passes/local_shadow_pass.h"

#include <algorithm>
#include <cmath>
#include <span>

#include "engine/renderer/assets/meshlet_builder.h"
#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

namespace {

scene::Mat4 BuildLookAtMatrix(const scene::Vec3& eye, const scene::Vec3& dir,
                              const scene::Vec3& upHint) noexcept {
    scene::Vec3 f = dir;
    const float fLen = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
    if (fLen > 1e-6f) {
        f = {f.x / fLen, f.y / fLen, f.z / fLen};
    } else {
        f = {0.0f, -1.0f, 0.0f};
    }
    scene::Vec3 up = upHint;
    if (std::abs(f.x * up.x + f.y * up.y + f.z * up.z) > 0.96f) {
        up = {1.0f, 0.0f, 0.0f};
    }
    // Right = normalize(cross(f, up))
    scene::Vec3 r{f.y * up.z - f.z * up.y, f.z * up.x - f.x * up.z, f.x * up.y - f.y * up.x};
    const float rLen = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
    if (rLen > 1e-6f) {
        r = {r.x / rLen, r.y / rLen, r.z / rLen};
    }
    // True up = cross(r, f)
    scene::Vec3 u{r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x};

    scene::Mat4 m = scene::Mat4::Identity();
    m.m[0 * 4 + 0] = r.x;
    m.m[1 * 4 + 0] = r.y;
    m.m[2 * 4 + 0] = r.z;
    m.m[3 * 4 + 0] = -(r.x * eye.x + r.y * eye.y + r.z * eye.z);

    m.m[0 * 4 + 1] = u.x;
    m.m[1 * 4 + 1] = u.y;
    m.m[2 * 4 + 1] = u.z;
    m.m[3 * 4 + 1] = -(u.x * eye.x + u.y * eye.y + u.z * eye.z);

    m.m[0 * 4 + 2] = -f.x;
    m.m[1 * 4 + 2] = -f.y;
    m.m[2 * 4 + 2] = -f.z;
    m.m[3 * 4 + 2] = (f.x * eye.x + f.y * eye.y + f.z * eye.z);
    return m;
}

}  // namespace

LocalShadowPass::~LocalShadowPass() { Shutdown(); }

rhi::Result LocalShadowPass::Initialize(rhi::Device& device, rhi::Format depthFormat) {
    Shutdown();
    device_ = &device;
    depthFormat_ = depthFormat;

    const rhi::Caps& caps = device.GetCaps();
    const auto rgba8Sup = device.QueryFormatSupport(rhi::Format::RGBA8Unorm);
    const auto depthSup = device.QueryFormatSupport(depthFormat_);
    if (!caps.computeShader ||
        !rhi::Has(rgba8Sup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled) ||
        !rhi::Has(depthSup, rhi::FormatSupport::DepthStencil | rhi::FormatSupport::Sampled)) {
        supported_ = false;
        rtSupported_ = false;
        return rhi::Result::Success();
    }

    rhi::SamplerDesc ps{};
    ps.minFilter = rhi::Filter::Nearest;
    ps.magFilter = rhi::Filter::Nearest;
    ps.mipFilter = rhi::Filter::Nearest;
    ps.addressU = rhi::AddressMode::ClampToEdge;
    ps.addressV = rhi::AddressMode::ClampToEdge;
    ps.addressW = rhi::AddressMode::ClampToEdge;
    ps.debugName = "LocalShadowPointClampSampler";
    rhi::Result r = device.CreateSampler(ps, pointClampSampler_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    // 1. 创建 2x2 1024x1024 D32Float 局部聚光灯阴影图集
    {
        rhi::TextureDesc ad{};
        ad.type = rhi::TextureType::Texture2D;
        ad.format = depthFormat_;
        ad.extent = {kAtlasSize, kAtlasSize, 1};
        ad.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::Sampled;
        ad.memory = rhi::MemoryType::GpuOnly;
        ad.debugName = "LocalLightShadowAtlas";
        r = device.CreateTexture(ad, atlasTex_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::TextureViewDesc atvd{};
        atvd.texture = atlasTex_;
        atvd.viewType = rhi::TextureViewType::Texture2D;
        atvd.format = depthFormat_;
        atvd.aspect = rhi::TextureAspect::DepthOnly;
        atvd.debugName = "LocalLightShadowAtlasView";
        r = device.CreateTextureView(atvd, atlasView_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    const rhi::ShaderLanguage lang = caps.shaderLanguage;

    // 2. 透视阴影图集深度渲染管线 (local_light_shadow_depth.vert)
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Vertex, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kLocalLightShadowDepthVertSpv), "main",
             "LocalShadowDepthVS"},
            depthVs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 2> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
            {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false,
             {}},
        }};
        r = device.CreateBindingLayout({items, "LocalShadowDepthBL"}, depthBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{depthBL_};
        r = device.CreatePipelineLayout({ls, 4, "LocalShadowDepthPL"}, depthPL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::VertexBinding, 1> vbs{{{0, sizeof(assets::SceneVertex), false, 1}}};
        std::array<rhi::VertexAttribute, 1> vas{{{0, 0, rhi::Format::RGB32Float, 0}}};
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Graphics;
        pso.vertexShader = depthVs_;
        pso.layout = depthPL_;
        pso.vertexInput = {vbs, vas};
        pso.rasterizer.cullMode = rhi::CullMode::None;
        pso.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
        pso.depthStencil.depthTest = true;
        pso.depthStencil.depthWrite = true;
        pso.depthStencil.depthCompare = rhi::CompareOp::Less;
        pso.depthFormat = depthFormat_;
        pso.debugName = "LocalShadowDepthPSO";
        r = device.CreatePipeline(pso, depthPipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 3A. Atlas PCF 解析管线 (无光追通用)
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kLocalLightShadowAtlasCompSpv), "main",
             "LocalShadowAtlasResolveCS"},
            resolveAtlasCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 7> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
            {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "LocalShadowAtlasBL"}, resolveAtlasBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{resolveAtlasBL_};
        r = device.CreatePipelineLayout({ls, 0, "LocalShadowAtlasPL"}, resolveAtlasPL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = resolveAtlasCs_;
        pso.layout = resolveAtlasPL_;
        pso.debugName = "LocalShadowAtlasResolvePSO";
        r = device.CreatePipeline(pso, resolveAtlasPipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 3B. Hardware RayQuery 解析管线 (Spot + Point 全向软阴影)
    if (caps.rayQuery) {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kLocalLightShadowRtCompSpv), "main",
             "LocalShadowRtResolveCS"},
            resolveRtCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 8> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
            {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {7, rhi::BindingType::AccelerationStructure, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
        }};
        r = device.CreateBindingLayout({items, "LocalShadowRtBL"}, resolveRtBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{resolveRtBL_};
        r = device.CreatePipelineLayout({ls, 0, "LocalShadowRtPL"}, resolveRtPL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = resolveRtCs_;
        pso.layout = resolveRtPL_;
        pso.debugName = "LocalShadowRtResolvePSO";
        r = device.CreatePipeline(pso, resolveRtPipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rtSupported_ = true;
    }

    supported_ = true;
    return rhi::Result::Success();
}

void LocalShadowPass::DestroyMaskTarget() {
    if (!device_) return;
    if (maskView_.IsValid()) {
        (void)device_->Destroy(maskView_);
        maskView_ = {};
    }
    if (maskTex_.IsValid()) {
        (void)device_->Destroy(maskTex_);
        maskTex_ = {};
    }
    maskW_ = maskH_ = 0;
}

void LocalShadowPass::Shutdown() {
    if (!device_) return;
    DestroyMaskTarget();
    auto destroyH = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(resolveRtPipeline_);
    destroyH(resolveRtPL_);
    destroyH(resolveRtBL_);
    destroyH(resolveRtCs_);
    destroyH(resolveAtlasPipeline_);
    destroyH(resolveAtlasPL_);
    destroyH(resolveAtlasBL_);
    destroyH(resolveAtlasCs_);
    destroyH(depthPipeline_);
    destroyH(depthPL_);
    destroyH(depthBL_);
    destroyH(depthVs_);
    destroyH(atlasView_);
    destroyH(atlasTex_);
    destroyH(pointClampSampler_);
    supported_ = false;
    rtSupported_ = false;
    device_ = nullptr;
}

rhi::Result LocalShadowPass::EnsureMaskTarget(uint32_t width, uint32_t height, bool& outResized) {
    outResized = false;
    if (!device_ || !supported_) return rhi::Result::Success();
    const uint32_t w = std::max(1u, width);
    const uint32_t h = std::max(1u, height);
    if (maskTex_.IsValid() && maskW_ == w && maskH_ == h) {
        return rhi::Result::Success();
    }
    DestroyMaskTarget();

    rhi::TextureDesc md{};
    md.type = rhi::TextureType::Texture2D;
    md.format = rhi::Format::RGBA8Unorm;
    md.extent = {w, h, 1};
    md.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    md.memory = rhi::MemoryType::GpuOnly;
    md.debugName = "LocalLightShadowMask4Ch";
    rhi::Result r = device_->CreateTexture(md, maskTex_);
    if (!r.ok()) return r;
    r = device_->CreateTextureView(
        {maskTex_, rhi::TextureViewType::Texture2D, rhi::Format::RGBA8Unorm}, maskView_);
    if (!r.ok()) return r;

    maskW_ = w;
    maskH_ = h;
    outResized = true;
    return rhi::Result::Success();
}

uint32_t LocalShadowPass::SelectShadowLights(std::vector<ClusterLightGpu>& lights,
                                             bool allowPointLights,
                                             LocalShadowUniformBlock& outUbo) noexcept {
    outUbo = LocalShadowUniformBlock{};
    for (auto& lt : lights) {
        lt.outerCosAndType[2] = -1.0f;
    }

    struct Candidate {
        uint32_t index = 0;
        bool isSpot = false;
        float score = 0.0f;
    };
    std::vector<Candidate> cands;
    cands.reserve(lights.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(lights.size()); ++i) {
        const auto& lt = lights[i];
        const bool isSpot = (lt.outerCosAndType[1] > 0.5f);
        if (!isSpot && !allowPointLights) continue;
        const float lum = 0.2126f * lt.colorAndIntensity[0] + 0.7152f * lt.colorAndIntensity[1] +
                          0.0722f * lt.colorAndIntensity[2];
        const float score = lt.colorAndIntensity[3] * std::max(lum, 0.1f) *
                            std::max(lt.posAndRadius[3], 1.0f) * (isSpot ? 2.0f : 1.0f);
        cands.push_back({i, isSpot, score});
    }
    std::stable_sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) {
        if (a.isSpot != b.isSpot) return a.isSpot;
        return a.score > b.score;
    });

    const uint32_t count =
        std::min<uint32_t>(kMaxShadowLights, static_cast<uint32_t>(cands.size()));
    for (uint32_t s = 0; s < count; ++s) {
        const uint32_t li = cands[s].index;
        auto& lt = lights[li];
        lt.outerCosAndType[2] = static_cast<float>(s);
        outUbo.lightIndices[s] = li;

        if (lt.outerCosAndType[1] > 0.5f) {
            const float outerCos = std::clamp(lt.outerCosAndType[0], -0.95f, 0.995f);
            const float halfAngle = std::acos(outerCos);
            const float fovY = std::clamp(halfAngle * 2.08f, 0.25f, 2.65f);
            const float farZ = std::max(2.0f, lt.posAndRadius[3]);
            const float nearZ = std::clamp(farZ * 0.015f, 0.12f, 0.5f);
            const scene::Vec3 eye{lt.posAndRadius[0], lt.posAndRadius[1], lt.posAndRadius[2]};
            const scene::Vec3 dir{lt.dirAndInnerCos[0], lt.dirAndInnerCos[1], lt.dirAndInnerCos[2]};
            const scene::Mat4 view = BuildLookAtMatrix(eye, dir, {0.0f, 1.0f, 0.0f});
            const scene::Mat4 proj = scene::Mat4::PerspectiveZeroToOne(fovY, 1.0f, nearZ, farZ);
            outUbo.lightViewProj[s] = scene::Mat4::Multiply(proj, view);
        } else {
            outUbo.lightViewProj[s] = scene::Mat4::Identity();
        }
    }

    outUbo.shadowParams[0] = static_cast<float>(count);
    outUbo.shadowParams[1] = 0.0012f;
    outUbo.shadowParams[2] = 1.5f;
    outUbo.shadowParams[3] = static_cast<float>(kAtlasSize);
    return count;
}

rhi::Result LocalShadowPass::RecordAtlasDepth(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> localShadowUbo, rhi::Handle<rhi::Buffer> instanceBuffer,
    rhi::Handle<rhi::Buffer> vertexBuffer, rhi::Handle<rhi::Buffer> indexBuffer,
    const std::vector<gpu_driven::GpuInstanceInput>& instances,
    const std::vector<uint8_t>& instanceIsTransparent, uint32_t activeCount,
    const LocalShadowUniformBlock& ubo) const {
    if (!supported_ || !depthPipeline_.IsValid() || !atlasView_.IsValid()) {
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 2> items{};
    items[0].binding = 0;
    items[0].buffer = localShadowUbo;
    items[1].binding = 1;
    items[1].buffer = instanceBuffer;

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {depthBL_, items, "LocalShadowDepthBS"}, {rhi::ShaderStageFlags::Vertex, 0, true}, bs);
    if (!r.ok()) return r;

    rhi::RenderPassAttachment depthAtt{};
    depthAtt.view = atlasView_;
    depthAtt.loadOp = rhi::LoadOp::Clear;
    depthAtt.storeOp = rhi::StoreOp::Store;
    depthAtt.clear.kind = rhi::ClearValue::Kind::DepthStencil;
    depthAtt.clear.depth = 1.0f;

    rhi::RenderPassDesc rp{};
    rp.depthStencil = depthAtt;
    rp.hasDepthStencil = true;
    rp.renderArea = {0, 0, kAtlasSize, kAtlasSize};
    rp.debugName = "LocalShadowAtlasDepth";

    cmd.BeginRenderPass(rp);
    cmd.SetPipeline(depthPipeline_);
    cmd.SetBindingSet(0, bs);
    cmd.SetVertexBuffer(0, vertexBuffer, 0);
    cmd.SetIndexBuffer(indexBuffer, 0, rhi::IndexFormat::UInt32);

    const uint32_t nSlots = std::min(activeCount, kMaxShadowLights);
    for (uint32_t s = 0; s < nSlots; ++s) {
        if (ubo.lightIndices[s] == 0xFFFFFFFFu) continue;
        const int32_t ox = static_cast<int32_t>((s & 1u) * kTileSize);
        const int32_t oy = static_cast<int32_t>(((s >> 1u) & 1u) * kTileSize);
        cmd.SetViewport({static_cast<float>(ox), static_cast<float>(oy),
                         static_cast<float>(kTileSize), static_cast<float>(kTileSize), 0.0f, 1.0f});
        cmd.SetScissor({ox, oy, kTileSize, kTileSize});
        cmd.SetPushConstants(0, std::as_bytes(std::span(&s, 1)));

        for (size_t i = 0; i < instances.size(); ++i) {
            if (i < instanceIsTransparent.size() && instanceIsTransparent[i] != 0u) continue;
            const auto& inst = instances[i];
            cmd.DrawIndexed(inst.indexCount, 1u, inst.firstIndex, inst.vertexOffset,
                            inst.firstInstance);
        }
    }

    cmd.EndRenderPass();
    return rhi::Result::Success();
}

rhi::Result LocalShadowPass::RecordResolve(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> localShadowUbo,
    rhi::Handle<rhi::Buffer> clusterLightBuffer, rhi::Handle<rhi::TextureView> depthView,
    rhi::Handle<rhi::AccelerationStructure> sceneTlas, bool useRayQuery, uint32_t width,
    uint32_t height) const {
    if (!supported_ || !maskView_.IsValid()) {
        return rhi::Result::Success();
    }

    const bool runRt =
        useRayQuery && rtSupported_ && resolveRtPipeline_.IsValid() && sceneTlas.IsValid();

    if (runRt) {
        std::array<rhi::BindingItem, 8> items{};
        items[0].binding = 0;
        items[0].buffer = cameraUbo;
        items[1].binding = 1;
        items[1].buffer = localShadowUbo;
        items[2].binding = 2;
        items[2].buffer = clusterLightBuffer;
        items[3].binding = 3;
        items[3].textureView = depthView;
        items[4].binding = 4;
        items[4].textureView = depthView;
        items[5].binding = 5;
        items[5].sampler = pointClampSampler_;
        items[6].binding = 6;
        items[6].textureView = maskView_;
        items[7].binding = 7;
        items[7].accelerationStructure = sceneTlas;

        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {resolveRtBL_, items, "LocalShadowRtResolveBS"},
            {rhi::ShaderStageFlags::Compute, 0, true}, bs);
        if (!r.ok()) return r;

        cmd.SetPipeline(resolveRtPipeline_);
        cmd.SetBindingSet(0, bs);
        cmd.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 7> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = localShadowUbo;
    items[2].binding = 2;
    items[2].buffer = clusterLightBuffer;
    items[3].binding = 3;
    items[3].textureView = depthView;
    items[4].binding = 4;
    items[4].textureView = atlasView_;
    items[5].binding = 5;
    items[5].sampler = pointClampSampler_;
    items[6].binding = 6;
    items[6].textureView = maskView_;

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {resolveAtlasBL_, items, "LocalShadowAtlasResolveBS"},
        {rhi::ShaderStageFlags::Compute, 0, true}, bs);
    if (!r.ok()) return r;

    cmd.SetPipeline(resolveAtlasPipeline_);
    cmd.SetBindingSet(0, bs);
    cmd.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
