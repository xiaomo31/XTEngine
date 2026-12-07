#include "engine/renderer/passes/csm_shadow_pass.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "engine/renderer/assets/meshlet_builder.h"
#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {
namespace {

scene::Mat4 OrthoZeroToOneRH(float left, float right, float bottom, float top, float zNear,
                             float zFar) noexcept {
    scene::Mat4 m{};
    m.m[0] = 2.0f / (right - left);
    m.m[5] = 2.0f / (top - bottom);
    m.m[10] = -1.0f / (zFar - zNear);
    m.m[12] = -(right + left) / (right - left);
    m.m[13] = -(top + bottom) / (top - bottom);
    m.m[14] = -zNear / (zFar - zNear);
    m.m[15] = 1.0f;
    return m;
}

scene::Vec3 TransformPoint(const scene::Mat4& m, const scene::Vec3& p) noexcept {
    const float x = m.m[0] * p.x + m.m[4] * p.y + m.m[8] * p.z + m.m[12];
    const float y = m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13];
    const float z = m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14];
    const float w = m.m[3] * p.x + m.m[7] * p.y + m.m[11] * p.z + m.m[15];
    const float invW = (std::abs(w) > 1e-6f) ? (1.0f / w) : 1.0f;
    return {x * invW, y * invW, z * invW};
}

}  // namespace

CsmShadowPass::~CsmShadowPass() { Shutdown(); }

rhi::Result CsmShadowPass::Initialize(rhi::Device& device, uint32_t mapSize) {
    Shutdown();
    device_ = &device;
    mapSize_ = std::clamp<uint32_t>(mapSize, 256u, 2048u);

    const rhi::Caps& caps = device.GetCaps();
    const auto d32Sup = device.QueryFormatSupport(rhi::Format::D32Float);
    const auto rgba8Sup = device.QueryFormatSupport(rhi::Format::RGBA8Unorm);
    if (!caps.computeShader ||
        !rhi::Has(d32Sup, rhi::FormatSupport::DepthStencil | rhi::FormatSupport::Sampled) ||
        !rhi::Has(rgba8Sup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled)) {
        supported_ = false;
        return rhi::Result::Success();
    }

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.addressW = rhi::AddressMode::ClampToEdge;
    sd.debugName = "CsmClampNearestSampler";
    rhi::Result r = device.CreateSampler(sd, clampSampler_);
    if (!r.ok()) return r;

    for (uint32_t i = 0; i < kCascadeCount; ++i) {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::D32Float;
        td.extent = {mapSize_, mapSize_, 1};
        td.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::Sampled;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = "CsmCascadeDepth";
        r = device.CreateTexture(td, cascades_[i].texture);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        rhi::TextureViewDesc tvd{};
        tvd.texture = cascades_[i].texture;
        tvd.viewType = rhi::TextureViewType::Texture2D;
        tvd.format = rhi::Format::D32Float;
        tvd.aspect = rhi::TextureAspect::All;
        tvd.debugName = "CsmCascadeDepthView";
        r = device.CreateTextureView(tvd, cascades_[i].view);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 1. 深度渲染管线 (csm_depth.vert)
    const rhi::ShaderLanguage lang = caps.shaderLanguage;
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Vertex, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kCsmDepthVertSpv), "main", "CsmDepthVS"},
            depthVs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 2> entries{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
            {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
        }};
        r = device.CreateBindingLayout({entries, "CsmDepthBL"}, depthBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::Handle<rhi::BindingLayout>, 1> sets{depthBL_};
        r = device.CreatePipelineLayout({sets, 16, "CsmDepthPL"}, depthPL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::VertexBinding, 1> vbs{{{0, sizeof(assets::SceneVertex), false, 1}}};
        std::array<rhi::VertexAttribute, 4> vas{{
            {0, 0, rhi::Format::RGB32Float, 0},
            {1, 0, rhi::Format::RGB32Float, 12},
            {2, 0, rhi::Format::RG32Float, 24},
            {3, 0, rhi::Format::RGBA32Float, 32},
        }};
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Graphics;
        pd.vertexShader = depthVs_;
        pd.layout = depthPL_;
        pd.vertexInput = {vbs, vas};
        pd.rasterizer.cullMode = rhi::CullMode::None;
        pd.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
        pd.depthStencil.depthTest = true;
        pd.depthStencil.depthWrite = true;
        pd.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
        pd.depthFormat = rhi::Format::D32Float;
        pd.debugName = "CsmCascadeDepthPSO";
        r = device.CreatePipeline(pd, depthPipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 2. Compute 9-tap PCF 解析管线 (csm_resolve.comp)
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kCsmResolveCompSpv), "main",
             "CsmResolveCS"},
            resolveCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 8> entries{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {7, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({entries, "CsmResolveBL"}, resolveBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::Handle<rhi::BindingLayout>, 1> sets{resolveBL_};
        r = device.CreatePipelineLayout({sets, 0, "CsmResolvePL"}, resolvePL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Compute;
        pd.computeShader = resolveCs_;
        pd.layout = resolvePL_;
        pd.debugName = "CsmResolvePSO";
        r = device.CreatePipeline(pd, resolvePipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    supported_ = true;
    return rhi::Result::Success();
}

void CsmShadowPass::Shutdown() {
    if (!device_) return;
    auto destroyIf = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyIf(resolvePipeline_);
    destroyIf(resolvePL_);
    destroyIf(resolveBL_);
    destroyIf(resolveCs_);
    destroyIf(depthPipeline_);
    destroyIf(depthPL_);
    destroyIf(depthBL_);
    destroyIf(depthVs_);
    for (auto& c : cascades_) {
        destroyIf(c.view);
        destroyIf(c.texture);
    }
    destroyIf(clampSampler_);
    supported_ = false;
    device_ = nullptr;
}

CsmUniformBlock CsmShadowPass::ComputeUniforms(const scene::FpsCamera& camera, float aspect,
                                               const float lightDir[3], float maxShadowDist,
                                               float pcfRadiusTexels) const noexcept {
    CsmUniformBlock out{};
    const float nearZ = std::max(camera.GetNearZ(), 0.05f);
    const float farZ = std::min(camera.GetFarZ(), std::max(nearZ + 4.0f, maxShadowDist));
    constexpr float kLambda = 0.65f;

    float splits[kCascadeCount + 1];
    splits[0] = nearZ;
    for (uint32_t i = 0; i < kCascadeCount; ++i) {
        const float p = static_cast<float>(i + 1) / static_cast<float>(kCascadeCount);
        const float logSplit = nearZ * std::pow(farZ / nearZ, p);
        const float uniSplit = nearZ + (farZ - nearZ) * p;
        splits[i + 1] = kLambda * logSplit + (1.0f - kLambda) * uniSplit;
        out.splitDepths[i] = splits[i + 1];
    }
    out.splitDepths[3] = farZ;
    out.shadowParams[0] = 1.0f / static_cast<float>(std::max(1u, mapSize_));
    out.shadowParams[1] = 0.00028f;
    out.shadowParams[2] = 0.022f;
    out.shadowParams[3] = std::clamp(pcfRadiusTexels, 0.5f, 4.0f);

    // 归一化指向太阳的光照方向
    const float lLen = std::sqrt(lightDir[0] * lightDir[0] + lightDir[1] * lightDir[1] +
                                 lightDir[2] * lightDir[2]);
    const scene::Vec3 L = (lLen > 1e-5f)
                              ? scene::Vec3{lightDir[0] / lLen, lightDir[1] / lLen,
                                            lightDir[2] / lLen}
                              : scene::Vec3{0.42f, 0.80f, 0.42f};
    const scene::Vec3 up = (std::abs(L.y) < 0.95f) ? scene::Vec3{0.0f, 1.0f, 0.0f}
                                                   : scene::Vec3{0.0f, 0.0f, 1.0f};
    const scene::Mat4 camView = camera.GetViewMatrix();
    constexpr float kFovYRad = 60.0f * 3.14159265359f / 180.0f;

    for (uint32_t c = 0; c < kCascadeCount; ++c) {
        const float sNear = splits[c];
        const float sFar = splits[c + 1];
        const scene::Mat4 sliceProj = scene::Mat4::PerspectiveZeroToOne(kFovYRad, aspect, sNear, sFar);
        const scene::Mat4 invSliceVP = scene::Mat4::Invert(scene::Mat4::Multiply(sliceProj, camView));

        std::array<scene::Vec3, 8> corners{};
        scene::Vec3 center{0.0f, 0.0f, 0.0f};
        uint32_t idx = 0;
        for (int iz = 0; iz < 2; ++iz) {
            const float z = (iz == 0) ? 0.0f : 1.0f;
            for (int iy = 0; iy < 2; ++iy) {
                const float y = (iy == 0) ? -1.0f : 1.0f;
                for (int ix = 0; ix < 2; ++ix) {
                    const float x = (ix == 0) ? -1.0f : 1.0f;
                    corners[idx] = TransformPoint(invSliceVP, {x, y, z});
                    center.x += corners[idx].x;
                    center.y += corners[idx].y;
                    center.z += corners[idx].z;
                    ++idx;
                }
            }
        }
        center.x *= 0.125f;
        center.y *= 0.125f;
        center.z *= 0.125f;

        float radius = 1.0f;
        for (const auto& pt : corners) {
            const float dx = pt.x - center.x;
            const float dy = pt.y - center.y;
            const float dz = pt.z - center.z;
            radius = std::max(radius, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
        // 量化半径以消除相机微动导致的级联边界闪烁
        radius = std::ceil(radius * 4.0f) * 0.25f;

        const float zPad = std::max(24.0f, radius * 1.5f);
        const scene::Vec3 lightEye{center.x + L.x * (radius + zPad),
                                   center.y + L.y * (radius + zPad),
                                   center.z + L.z * (radius + zPad)};
        const scene::Mat4 lightView = scene::Mat4::LookAtRH(lightEye, center, up);
        scene::Mat4 lightProj =
            OrthoZeroToOneRH(-radius, radius, -radius, radius, 0.2f, 2.0f * (radius + zPad));
        scene::Mat4 lightVP = scene::Mat4::Multiply(lightProj, lightView);

        // 纹素空间对齐（Texel Snapping）彻底抑制旋转相机时的阴影锯齿爬行
        scene::Vec3 shadowOrigin = TransformPoint(lightVP, {0.0f, 0.0f, 0.0f});
        const float halfMap = static_cast<float>(mapSize_) * 0.5f;
        shadowOrigin.x *= halfMap;
        shadowOrigin.y *= halfMap;
        const float roundX = std::round(shadowOrigin.x);
        const float roundY = std::round(shadowOrigin.y);
        const float offX = (roundX - shadowOrigin.x) / halfMap;
        const float offY = (roundY - shadowOrigin.y) / halfMap;
        lightProj.m[12] += offX;
        lightProj.m[13] += offY;

        out.lightViewProj[c] = scene::Mat4::Multiply(lightProj, lightView);
    }

    return out;
}

rhi::Result CsmShadowPass::RecordCascadeDepths(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> csmUbo, rhi::Handle<rhi::Buffer> instanceBuf,
    rhi::Handle<rhi::Buffer> vertexBuf, rhi::Handle<rhi::Buffer> indexBuf,
    std::span<const gpu_driven::GpuInstanceInput> instances,
    std::span<const uint8_t> instanceIsTransparent) const {
    if (!supported_ || !depthPipeline_.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState, "CsmShadowPass not initialized");
    }

    std::array<rhi::BindingItem, 2> items{};
    items[0].binding = 0;
    items[0].buffer = csmUbo;
    items[1].binding = 1;
    items[1].buffer = instanceBuf;
    rhi::Handle<rhi::BindingSet> bs{};
    rhi::StageSplitBindingHint hint{rhi::ShaderStageFlags::Vertex, 0, false};
    rhi::Result r = descriptorCache.AcquireStageSplitSet({depthBL_, items, "CsmDepthBS"}, hint, bs);
    if (!r.ok()) return r;

    for (uint32_t c = 0; c < kCascadeCount; ++c) {
        rhi::RenderPassAttachment depthAtt{};
        depthAtt.view = cascades_[c].view;
        depthAtt.loadOp = rhi::LoadOp::Clear;
        depthAtt.storeOp = rhi::StoreOp::Store;
        depthAtt.clear.kind = rhi::ClearValue::Kind::DepthStencil;
        depthAtt.clear.depth = 1.0f;

        rhi::RenderPassDesc rp{};
        rp.depthStencil = depthAtt;
        rp.hasDepthStencil = true;
        rp.renderArea = {0, 0, mapSize_, mapSize_};
        rp.debugName = "CsmCascadeDepthRP";

        const uint32_t pc[4] = {c, 0u, 0u, 0u};
        cmd.BeginRenderPass(rp);
        cmd.SetViewport({0.0f, 0.0f, static_cast<float>(mapSize_), static_cast<float>(mapSize_),
                         0.0f, 1.0f});
        cmd.SetScissor({0, 0, mapSize_, mapSize_});
        cmd.SetPipeline(depthPipeline_);
        cmd.SetBindingSet(0, bs);
        cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
        cmd.SetVertexBuffer(0, vertexBuf, 0);
        cmd.SetIndexBuffer(indexBuf, 0, rhi::IndexFormat::UInt32);

        for (uint32_t i = 0; i < static_cast<uint32_t>(instances.size()); ++i) {
            if (i < instanceIsTransparent.size() && instanceIsTransparent[i] != 0u) continue;
            const auto& inst = instances[i];
            if (inst.indexCount == 0) continue;
            cmd.DrawIndexed(inst.indexCount, 1u, inst.firstIndex, inst.vertexOffset, i);
        }
        cmd.EndRenderPass();
    }
    return rhi::Result::Success();
}

rhi::Result CsmShadowPass::RecordResolve(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> csmUbo,
    rhi::Handle<rhi::TextureView> sceneDepthView,
    rhi::Handle<rhi::TextureView> outShadowAoView,
    uint32_t width, uint32_t height) const {
    if (!supported_ || !resolvePipeline_.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState, "CsmShadowPass not initialized");
    }

    std::array<rhi::BindingItem, 8> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = csmUbo;
    items[2].binding = 2;
    items[2].textureView = sceneDepthView;
    items[3].binding = 3;
    items[3].textureView = cascades_[0].view;
    items[4].binding = 4;
    items[4].textureView = cascades_[1].view;
    items[5].binding = 5;
    items[5].textureView = cascades_[2].view;
    items[6].binding = 6;
    items[6].sampler = clampSampler_;
    items[7].binding = 7;
    items[7].textureView = outShadowAoView;

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::StageSplitBindingHint hint{rhi::ShaderStageFlags::Compute, 0, false};
    rhi::Result r =
        descriptorCache.AcquireStageSplitSet({resolveBL_, items, "CsmResolveBS"}, hint, bs);
    if (!r.ok()) return r;

    cmd.SetPipeline(resolvePipeline_);
    cmd.SetBindingSet(0, bs);
    cmd.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
