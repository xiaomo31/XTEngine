#include "engine/renderer/passes/eco_prop_pass.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {
namespace {

constexpr float kPi = 3.14159265359f;

struct EcoVertex {
    float px, py, pz;
    float nx, ny, nz;
    float windWeight;
    float partId;  // 0=bark, 1=palmFrond, 2=pineCanopy, 3=rock, 4=coconut
};
static_assert(sizeof(EcoVertex) == 32u, "EcoVertex must be 32 bytes");

struct Vec3f {
    float x, y, z;
};

Vec3f Normalize3(Vec3f v) noexcept {
    const float len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (len < 1e-6f) return {0.0f, 1.0f, 0.0f};
    return {v.x / len, v.y / len, v.z / len};
}

Vec3f Cross3(Vec3f a, Vec3f b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// Appends a tapered curved trunk segment tube
void AppendCurvedTrunk(std::vector<EcoVertex>& verts, std::vector<uint32_t>& indices,
                       uint32_t rings, uint32_t sides, float height, float baseR, float topR,
                       float leanX, float partId) {
    const uint32_t baseV = static_cast<uint32_t>(verts.size());
    for (uint32_t r = 0u; r <= rings; ++r) {
        const float t = static_cast<float>(r) / static_cast<float>(rings);
        const float y = t * height;
        const float cx = leanX * t * t;
        const float rad = baseR + (topR - baseR) * std::pow(t, 0.72f);
        const float windW = t * 0.85f;
        for (uint32_t s = 0u; s <= sides; ++s) {
            const float a = (static_cast<float>(s) / static_cast<float>(sides)) * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            Vec3f n = Normalize3({ca, 0.12f, sa});
            verts.push_back({cx + ca * rad, y, sa * rad, n.x, n.y, n.z, windW, partId});
        }
    }
    const uint32_t stride = sides + 1u;
    for (uint32_t r = 0u; r < rings; ++r) {
        for (uint32_t s = 0u; s < sides; ++s) {
            const uint32_t i0 = baseV + r * stride + s;
            const uint32_t i1 = i0 + 1u;
            const uint32_t i2 = i0 + stride;
            const uint32_t i3 = i2 + 1u;
            indices.push_back(i0);
            indices.push_back(i2);
            indices.push_back(i1);
            indices.push_back(i1);
            indices.push_back(i2);
            indices.push_back(i3);
        }
    }
}

// Appends a single arching segmented tropical palm frond radiating from crown
void AppendPalmFrond(std::vector<EcoVertex>& verts, std::vector<uint32_t>& indices,
                     Vec3f crownOrigin, float yawRad, float length, float width, float droop,
                     uint32_t segs) {
    const float cy = std::cos(yawRad);
    const float sy = std::sin(yawRad);
    const Vec3f fwd{cy, 0.0f, sy};
    const Vec3f side{-sy, 0.0f, cy};
    const uint32_t baseV = static_cast<uint32_t>(verts.size());

    for (uint32_t i = 0u; i <= segs; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(segs);
        const float dist = t * length;
        const float archY = std::sin(t * kPi * 0.72f) * (length * 0.28f) - t * t * droop;
        const float halfW = width * std::sin(std::clamp(t * 0.92f + 0.08f, 0.0f, 1.0f) * kPi) *
                            (1.0f - 0.35f * t);
        const float windW = std::clamp(0.75f + t * 0.35f, 0.0f, 1.0f);
        const Vec3f spine{crownOrigin.x + fwd.x * dist, crownOrigin.y + archY,
                          crownOrigin.z + fwd.z * dist};
        const Vec3f spineUp = Normalize3({-fwd.x * (t * 0.45f - 0.15f), 1.0f,
                                          -fwd.z * (t * 0.45f - 0.15f)});
        const Vec3f leftN = Normalize3({spineUp.x - side.x * 0.45f, spineUp.y,
                                        spineUp.z - side.z * 0.45f});
        const Vec3f rightN = Normalize3({spineUp.x + side.x * 0.45f, spineUp.y,
                                         spineUp.z + side.z * 0.45f});
        const float leafDip = halfW * 0.22f;

        verts.push_back({spine.x - side.x * halfW, spine.y - leafDip, spine.z - side.z * halfW,
                         leftN.x, leftN.y, leftN.z, windW, 1.0f});
        verts.push_back({spine.x, spine.y + leafDip * 0.35f, spine.z, spineUp.x, spineUp.y,
                         spineUp.z, windW, 1.0f});
        verts.push_back({spine.x + side.x * halfW, spine.y - leafDip, spine.z + side.z * halfW,
                         rightN.x, rightN.y, rightN.z, windW, 1.0f});
    }

    for (uint32_t i = 0u; i < segs; ++i) {
        const uint32_t row0 = baseV + i * 3u;
        const uint32_t row1 = row0 + 3u;
        // Left blade strip
        indices.push_back(row0 + 0u);
        indices.push_back(row1 + 0u);
        indices.push_back(row0 + 1u);
        indices.push_back(row0 + 1u);
        indices.push_back(row1 + 0u);
        indices.push_back(row1 + 1u);
        // Right blade strip
        indices.push_back(row0 + 1u);
        indices.push_back(row1 + 1u);
        indices.push_back(row0 + 2u);
        indices.push_back(row0 + 2u);
        indices.push_back(row1 + 1u);
        indices.push_back(row1 + 2u);
    }
}

// Appends a tiered pine canopy cone
void AppendConeTier(std::vector<EcoVertex>& verts, std::vector<uint32_t>& indices,
                    float baseY, float height, float baseR, uint32_t sides, float totalTreeH,
                    float partId) {
    const uint32_t baseV = static_cast<uint32_t>(verts.size());
    const float tipWind = std::clamp((baseY + height) / std::max(totalTreeH, 1.0f), 0.2f, 1.0f);
    const float baseWind = std::clamp(baseY / std::max(totalTreeH, 1.0f), 0.15f, 1.0f);
    verts.push_back({0.0f, baseY + height, 0.0f, 0.0f, 1.0f, 0.0f, tipWind, partId});
    for (uint32_t s = 0u; s <= sides; ++s) {
        const float a = (static_cast<float>(s) / static_cast<float>(sides)) * 2.0f * kPi;
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        const float jag = 1.0f + 0.12f * std::sin(a * 3.0f + baseY * 2.0f);
        Vec3f n = Normalize3({ca * height, baseR * 0.72f, sa * height});
        verts.push_back({ca * baseR * jag, baseY, sa * baseR * jag, n.x, n.y, n.z, baseWind, partId});
    }
    for (uint32_t s = 0u; s < sides; ++s) {
        indices.push_back(baseV);
        indices.push_back(baseV + 1u + s);
        indices.push_back(baseV + 2u + s);
    }
}

// Appends an organic displaced faceted volcanic basalt boulder
void AppendBasaltBoulder(std::vector<EcoVertex>& verts, std::vector<uint32_t>& indices,
                         uint32_t latSegs, uint32_t lonSegs, Vec3f offset, Vec3f scale,
                         float phaseSeed, float partId) {
    const uint32_t baseV = static_cast<uint32_t>(verts.size());
    std::vector<Vec3f> pts;
    pts.reserve((latSegs + 1u) * (lonSegs + 1u));
    for (uint32_t la = 0u; la <= latSegs; ++la) {
        const float v = static_cast<float>(la) / static_cast<float>(latSegs);
        const float phi = v * kPi;
        const float sp = std::sin(phi);
        const float cp = std::cos(phi);
        for (uint32_t lo = 0u; lo <= lonSegs; ++lo) {
            const float u = static_cast<float>(lo) / static_cast<float>(lonSegs);
            const float theta = u * 2.0f * kPi;
            const float dx = sp * std::cos(theta);
            const float dy = cp;
            const float dz = sp * std::sin(theta);
            const float disp = 1.0f +
                               0.19f * std::sin(dx * 3.1f + phaseSeed) * std::cos(dz * 2.7f) +
                               0.11f * std::cos(dy * 4.3f - dx * 2.4f + phaseSeed * 1.7f);
            // Flatten bottom slightly so boulders sit firmly embedded into sandy/rocky terrain
            const float yFlat = (dy < -0.2f) ? (-0.2f + (dy + 0.2f) * 0.45f) : dy;
            Vec3f p{offset.x + dx * scale.x * disp,
                    offset.y + (yFlat * 0.65f + 0.42f) * scale.y * disp,
                    offset.z + dz * scale.z * disp};
            pts.push_back(p);
            Vec3f n = Normalize3({dx / std::max(scale.x, 0.2f), dy / std::max(scale.y, 0.2f),
                                  dz / std::max(scale.z, 0.2f)});
            verts.push_back({p.x, p.y, p.z, n.x, n.y, n.z, 0.0f, partId});
        }
    }

    const uint32_t stride = lonSegs + 1u;
    for (uint32_t la = 0u; la < latSegs; ++la) {
        for (uint32_t lo = 0u; lo < lonSegs; ++lo) {
            const uint32_t i0 = baseV + la * stride + lo;
            const uint32_t i1 = i0 + 1u;
            const uint32_t i2 = i0 + stride;
            const uint32_t i3 = i2 + 1u;
            indices.push_back(i0);
            indices.push_back(i2);
            indices.push_back(i1);
            indices.push_back(i1);
            indices.push_back(i2);
            indices.push_back(i3);
        }
    }
    // Recompute crisp faceted vertex normals for rock realism
    for (size_t k = 0; k < indices.size(); k += 3) {
        if (indices[k] < baseV) continue;
        const EcoVertex& a = verts[indices[k]];
        const EcoVertex& b = verts[indices[k + 1]];
        const EcoVertex& c = verts[indices[k + 2]];
        Vec3f fn = Normalize3(Cross3({b.px - a.px, b.py - a.py, b.pz - a.pz},
                                     {c.px - a.px, c.py - a.py, c.pz - a.pz}));
        for (int j = 0; j < 3; ++j) {
            auto& tv = verts[indices[k + j]];
            tv.nx = fn.x;
            tv.ny = fn.y;
            tv.nz = fn.z;
        }
    }
}

void BuildPalmMesh(std::vector<EcoVertex>& verts, std::vector<uint32_t>& indices, bool lod1) {
    const float trunkH = 5.4f;
    const float leanX = 0.72f;
    AppendCurvedTrunk(verts, indices, lod1 ? 4u : 8u, lod1 ? 5u : 8u, trunkH, 0.25f, 0.13f, leanX,
                      0.0f);
    const Vec3f crown{leanX, trunkH - 0.12f, 0.0f};
    const uint32_t frondCount = lod1 ? 5u : 8u;
    const uint32_t segs = lod1 ? 3u : 5u;
    for (uint32_t f = 0u; f < frondCount; ++f) {
        const float yaw = (static_cast<float>(f) / static_cast<float>(frondCount)) * 2.0f * kPi +
                          0.25f;
        const float len = (f % 2u == 0u) ? 2.65f : 2.25f;
        const float droop = (f % 2u == 0u) ? 1.15f : 0.72f;
        AppendPalmFrond(verts, indices, crown, yaw, len, 0.44f, droop, segs);
    }
    if (!lod1) {
        // 3 hanging tropical coconuts tucked beneath crown
        for (uint32_t c = 0u; c < 3u; ++c) {
            const float a = static_cast<float>(c) * 2.094f + 0.4f;
            AppendBasaltBoulder(verts, indices, 3u, 5u,
                                {crown.x + std::cos(a) * 0.22f, crown.y - 0.35f,
                                 crown.z + std::sin(a) * 0.22f},
                                {0.15f, 0.17f, 0.15f}, static_cast<float>(c), 4.0f);
        }
    }
}

void BuildPineMesh(std::vector<EcoVertex>& verts, std::vector<uint32_t>& indices, bool lod1) {
    const float trunkH = 5.8f;
    AppendCurvedTrunk(verts, indices, lod1 ? 3u : 5u, lod1 ? 5u : 7u, trunkH * 0.75f, 0.24f, 0.09f,
                      0.08f, 0.0f);
    const uint32_t sides = lod1 ? 6u : 10u;
    AppendConeTier(verts, indices, 1.55f, 2.55f, 1.95f, sides, trunkH, 2.0f);
    AppendConeTier(verts, indices, 3.05f, 2.20f, 1.48f, sides, trunkH, 2.0f);
    if (!lod1) {
        AppendConeTier(verts, indices, 4.35f, 1.75f, 0.96f, sides, trunkH, 2.0f);
    }
}

void BuildRockMesh(std::vector<EcoVertex>& verts, std::vector<uint32_t>& indices, bool lod1) {
    AppendBasaltBoulder(verts, indices, lod1 ? 4u : 7u, lod1 ? 6u : 10u, {0.0f, -0.10f, 0.0f},
                        {1.35f, 0.92f, 1.18f}, 1.3f, 3.0f);
    if (!lod1) {
        AppendBasaltBoulder(verts, indices, 5u, 7u, {0.82f, -0.18f, 0.48f}, {0.68f, 0.52f, 0.62f},
                            4.7f, 3.0f);
    }
}

}  // namespace

rhi::Result EcoPropPass::BuildProceduralGeometry(rhi::Device& device) {
    std::vector<EcoVertex> verts;
    std::vector<uint32_t> indices;
    verts.reserve(2048);
    indices.reserve(6144);

    auto recordBucket = [&](uint32_t b, auto&& builderFn) {
        buckets_[b].vertexOffset = static_cast<int32_t>(verts.size());
        buckets_[b].firstIndex = static_cast<uint32_t>(indices.size());
        std::vector<EcoVertex> localV;
        std::vector<uint32_t> localI;
        builderFn(localV, localI);
        verts.insert(verts.end(), localV.begin(), localV.end());
        indices.insert(indices.end(), localI.begin(), localI.end());
        buckets_[b].indexCount = static_cast<uint32_t>(localI.size());
    };

    recordBucket(0u, [](auto& v, auto& i) { BuildPalmMesh(v, i, false); });
    recordBucket(1u, [](auto& v, auto& i) { BuildPalmMesh(v, i, true); });
    recordBucket(2u, [](auto& v, auto& i) { BuildPineMesh(v, i, false); });
    recordBucket(3u, [](auto& v, auto& i) { BuildPineMesh(v, i, true); });
    recordBucket(4u, [](auto& v, auto& i) { BuildRockMesh(v, i, false); });
    recordBucket(5u, [](auto& v, auto& i) { BuildRockMesh(v, i, true); });

    rhi::BufferDesc vbd{};
    vbd.size = static_cast<uint64_t>(verts.size()) * sizeof(EcoVertex);
    vbd.usage = rhi::BufferUsage::Vertex;
    vbd.memory = rhi::MemoryType::Upload;
    vbd.debugName = "EcoPropStaticVB";
    rhi::Result r = device.CreateBuffer(vbd, meshVb_);
    if (!r.ok()) return r;
    void* mapped = nullptr;
    r = device.MapBuffer(meshVb_, &mapped);
    if (!r.ok()) return r;
    std::memcpy(mapped, verts.data(), static_cast<size_t>(vbd.size));
    device.UnmapBuffer(meshVb_);

    rhi::BufferDesc ibd{};
    ibd.size = static_cast<uint64_t>(indices.size()) * sizeof(uint32_t);
    ibd.usage = rhi::BufferUsage::Index;
    ibd.memory = rhi::MemoryType::Upload;
    ibd.debugName = "EcoPropStaticIB";
    r = device.CreateBuffer(ibd, meshIb_);
    if (!r.ok()) return r;
    mapped = nullptr;
    r = device.MapBuffer(meshIb_, &mapped);
    if (!r.ok()) return r;
    std::memcpy(mapped, indices.data(), static_cast<size_t>(ibd.size));
    device.UnmapBuffer(meshIb_);

    return rhi::Result::Success();
}

rhi::Result EcoPropPass::Initialize(rhi::Device& device, rhi::Format hdrFormat,
                                    rhi::Format depthFormat) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    if (!caps.computeShader) return rhi::Result::Success();

    rhi::Result r = BuildProceduralGeometry(device);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    auto createGpuBuf = [&](uint64_t size, rhi::BufferUsage usage, const char* name,
                            rhi::Handle<rhi::Buffer>& out) {
        rhi::BufferDesc bd{};
        bd.size = size;
        bd.usage = usage;
        bd.memory = rhi::MemoryType::GpuOnly;
        bd.debugName = name;
        return device.CreateBuffer(bd, out);
    };

    r = createGpuBuf(uint64_t{kMaxProps} * sizeof(EcoPropInstanceGpu),
                     rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst, "EcoPropInputSSBO",
                     propInputBuf_);
    if (!r.ok()) { Shutdown(); return r; }

    r = createGpuBuf(uint64_t{kBucketCount} * kBucketCapacity * sizeof(EcoPropInstanceGpu),
                     rhi::BufferUsage::Storage, "EcoPropVisibleSSBO", visiblePropsBuf_);
    if (!r.ok()) { Shutdown(); return r; }

    r = createGpuBuf(uint64_t{kBucketCount} * 20u,
                     rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect |
                         rhi::BufferUsage::CopyDst,
                     "EcoPropIndirectArgs", indirectBuf_);
    if (!r.ok()) { Shutdown(); return r; }

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.addressW = rhi::AddressMode::ClampToEdge;
    sd.debugName = "EcoPropHizSampler";
    r = device.CreateSampler(sd, clampNearestSampler_);
    if (!r.ok()) { Shutdown(); return r; }

    // 1x1 fallback Hi-Z texture when Hi-Z occlusion culling is off
    {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::R32Float;
        td.extent = {1u, 1u, 1u};
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = "EcoPropFallbackHiZ";
        r = device.CreateTexture(td, fallbackHizTex_);
        if (!r.ok()) { Shutdown(); return r; }

        rhi::TextureViewDesc tvd{};
        tvd.texture = fallbackHizTex_;
        tvd.viewType = rhi::TextureViewType::Texture2D;
        tvd.format = rhi::Format::R32Float;
        r = device.CreateTextureView(tvd, fallbackHizView_);
        if (!r.ok()) { Shutdown(); return r; }
    }

    // 1. Compute Culling Pipeline
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, caps.shaderLanguage,
         compiled_shaders::SpvBytes(compiled_shaders::kEcoPropCullCompSpv), "main",
         "EcoPropCullCS"},
        cullCs_);
    if (!r.ok()) { Shutdown(); return r; }
    {
        std::array<rhi::BindingLayoutItem, 6> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "EcoPropCullBL"}, cullBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{cullBL_};
        r = device.CreatePipelineLayout({lays, 0, "EcoPropCullPL"}, cullPL_);
        if (!r.ok()) { Shutdown(); return r; }

        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Compute;
        pd.computeShader = cullCs_;
        pd.layout = cullPL_;
        pd.debugName = "EcoPropCullPSO";
        r = device.CreatePipeline(pd, cullPso_);
        if (!r.ok()) { Shutdown(); return r; }
    }

    // 2. Wind-Swaying Ecology Props Graphics Pipeline
    r = device.CreateShader(
        {rhi::ShaderStage::Vertex, caps.shaderLanguage,
         compiled_shaders::SpvBytes(compiled_shaders::kEcoPropWindVertSpv), "main",
         "EcoPropWindVS"},
        drawVs_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, caps.shaderLanguage,
         compiled_shaders::SpvBytes(compiled_shaders::kEcoPropWindFragSpv), "main",
         "EcoPropWindFS"},
        drawFs_);
    if (!r.ok()) { Shutdown(); return r; }
    {
        const rhi::ShaderStageFlags vsFs =
            rhi::ShaderStageFlags::Vertex | rhi::ShaderStageFlags::Fragment;
        std::array<rhi::BindingLayoutItem, 3> items{{
            {0, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
        }};
        r = device.CreateBindingLayout({items, "EcoPropDrawBL"}, drawBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{drawBL_};
        r = device.CreatePipelineLayout({lays, 0, "EcoPropDrawPL"}, drawPL_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::VertexBinding, 1> vbs{{{0, sizeof(EcoVertex), false, 1}}};
        std::array<rhi::VertexAttribute, 3> vas{{
            {0, 0, rhi::Format::RGB32Float, 0},
            {1, 0, rhi::Format::RGB32Float, 12},
            {2, 0, rhi::Format::RG32Float, 24},
        }};
        std::array<rhi::Format, 1> colorFmts{hdrFormat};

        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Graphics;
        pd.vertexShader = drawVs_;
        pd.fragmentShader = drawFs_;
        pd.layout = drawPL_;
        pd.vertexInput = {vbs, vas};
        pd.topology = rhi::PrimitiveTopology::TriangleList;
        pd.rasterizer.cullMode = rhi::CullMode::None;  // Palm fronds are double-sided
        pd.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
        pd.depthStencil.depthTest = true;
        pd.depthStencil.depthWrite = true;
        pd.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
        pd.renderTargetFormats = colorFmts;
        pd.depthFormat = depthFormat;
        pd.debugName = "EcoPropWindPSO";
        r = device.CreatePipeline(pd, drawPso_);
        if (!r.ok()) { Shutdown(); return r; }
    }

    supported_ = true;
    buffersInitialized_ = false;
    buffersInDrawRead_ = false;
    inputUploadedOnce_ = false;
    return rhi::Result::Success();
}

void EcoPropPass::Shutdown() {
    if (!device_) return;
    auto destroyH = [&](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(drawPso_);
    destroyH(drawPL_);
    destroyH(drawBL_);
    destroyH(drawVs_);
    destroyH(drawFs_);
    destroyH(cullPso_);
    destroyH(cullPL_);
    destroyH(cullBL_);
    destroyH(cullCs_);
    destroyH(fallbackHizView_);
    destroyH(fallbackHizTex_);
    destroyH(clampNearestSampler_);
    destroyH(indirectBuf_);
    destroyH(visiblePropsBuf_);
    destroyH(propInputBuf_);
    destroyH(meshIb_);
    destroyH(meshVb_);
    pendingProps_.clear();
    propCount_ = 0u;
    uploadPending_ = false;
    buffersInitialized_ = false;
    buffersInDrawRead_ = false;
    inputUploadedOnce_ = false;
    supported_ = false;
    device_ = nullptr;
}

void EcoPropPass::SetProps(std::span<const EcoPropInstanceGpu> props) {
    const size_t n = std::min(props.size(), static_cast<size_t>(kMaxProps));
    pendingProps_.assign(props.begin(), props.begin() + static_cast<std::ptrdiff_t>(n));
    propCount_ = static_cast<uint32_t>(n);
    uploadPending_ = (n > 0u);
}

void EcoPropPass::CopyPendingPropsToStaging(void* dstMapped) const noexcept {
    if (!dstMapped || pendingProps_.empty()) return;
    std::memcpy(dstMapped, pendingProps_.data(),
                pendingProps_.size() * sizeof(EcoPropInstanceGpu));
}

void EcoPropPass::FillBucketMetadata(EcoPropUniformBlock& ubo) const noexcept {
    for (uint32_t b = 0u; b < kBucketCount; ++b) {
        const uint32_t row = b / 4u;
        const uint32_t col = b % 4u;
        ubo.bucketIndexCounts[row][col] = buckets_[b].indexCount;
        ubo.bucketFirstIndices[row][col] = buckets_[b].firstIndex;
        ubo.bucketVertexOffsets[row][col] = buckets_[b].vertexOffset;
    }
}

rhi::Result EcoPropPass::RecordUploadAndCull(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                             rhi::Handle<rhi::Buffer> ecoUbo,
                                             rhi::Handle<rhi::Buffer> propStagingBuf,
                                             rhi::Handle<rhi::TextureView> hizView) {
    if (!supported_ || propCount_ == 0u) return rhi::Result::Success();

    auto makeBufB = [](rhi::Handle<rhi::Buffer> b, rhi::ResourceState before,
                       rhi::ResourceState after) {
        rhi::BarrierDesc bd{};
        bd.buffer = b;
        bd.before = before;
        bd.after = after;
        return bd;
    };

    // 1. Optional zero-WaitIdle upload of prop input buffer
    if (uploadPending_ && propStagingBuf.IsValid() && !pendingProps_.empty()) {
        rhi::BarrierDesc pre = makeBufB(
            propInputBuf_,
            inputUploadedOnce_ ? rhi::ResourceState::StorageRead : rhi::ResourceState::Undefined,
            rhi::ResourceState::CopyDst);
        cl.ResourceBarriers({&pre, 1});
        cl.CopyBuffer(propInputBuf_, 0u, propStagingBuf, 0u, GetPendingUploadBytes());
        rhi::BarrierDesc post =
            makeBufB(propInputBuf_, rhi::ResourceState::CopyDst, rhi::ResourceState::StorageRead);
        cl.ResourceBarriers({&post, 1});
        inputUploadedOnce_ = true;
        uploadPending_ = false;
    }

    if (!inputUploadedOnce_) return rhi::Result::Success();

    // 2. Ensure fallback Hi-Z texture is in ShaderRead if used
    if (!hizView.IsValid() && !buffersInitialized_) {
        rhi::BarrierDesc tb{};
        tb.texture = fallbackHizTex_;
        tb.range = {0, 1, 0, 1};
        tb.before = rhi::ResourceState::Undefined;
        tb.after = rhi::ResourceState::ShaderRead;
        cl.ResourceBarriers({&tb, 1});
    }

    // 3. Reset 6 indirect draw commands to 0
    {
        std::array<rhi::BarrierDesc, 2> preClear{{
            makeBufB(indirectBuf_,
                     buffersInDrawRead_ ? rhi::ResourceState::IndirectArgument
                                        : (buffersInitialized_ ? rhi::ResourceState::StorageReadWrite
                                                               : rhi::ResourceState::Undefined),
                     rhi::ResourceState::CopyDst),
            makeBufB(visiblePropsBuf_,
                     buffersInDrawRead_ ? rhi::ResourceState::StorageRead
                                        : (buffersInitialized_ ? rhi::ResourceState::StorageReadWrite
                                                               : rhi::ResourceState::Undefined),
                     rhi::ResourceState::StorageReadWrite),
        }};
        cl.ResourceBarriers(preClear);
    }
    cl.ClearBuffer(indirectBuf_, 0u, uint64_t{kBucketCount} * 20u, 0u);
    {
        rhi::BarrierDesc postClear =
            makeBufB(indirectBuf_, rhi::ResourceState::CopyDst, rhi::ResourceState::StorageReadWrite);
        cl.ResourceBarriers({&postClear, 1});
    }
    buffersInitialized_ = true;

    // 4. Dispatch eco_prop_cull.comp
    {
        const rhi::Handle<rhi::TextureView> safeHiz =
            hizView.IsValid() ? hizView : fallbackHizView_;
        std::array<rhi::BindingItem, 6> items{};
        items[0].binding = 0;
        items[0].buffer = ecoUbo;
        items[0].size = sizeof(EcoPropUniformBlock);
        items[1].binding = 1;
        items[1].buffer = propInputBuf_;
        items[1].size = uint64_t{kMaxProps} * sizeof(EcoPropInstanceGpu);
        items[2].binding = 2;
        items[2].buffer = visiblePropsBuf_;
        items[2].size = uint64_t{kBucketCount} * kBucketCapacity * sizeof(EcoPropInstanceGpu);
        items[3].binding = 3;
        items[3].buffer = indirectBuf_;
        items[3].size = uint64_t{kBucketCount} * 20u;
        items[4].binding = 4;
        items[4].textureView = safeHiz;
        items[5].binding = 5;
        items[5].sampler = clampNearestSampler_;

        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r = descCache.AcquireStageSplitSet(
            {cullBL_, items, "EcoPropCullBS"}, {rhi::ShaderStageFlags::Compute, 0, true}, bs);
        if (!r.ok()) return r;

        cl.SetPipeline(cullPso_);
        cl.SetBindingSet(0, bs);
        const uint32_t groups = std::max(1u, (propCount_ + 63u) / 64u);
        cl.Dispatch(groups, 1u, 1u);
    }

    // 5. Transition to draw read / indirect argument
    {
        std::array<rhi::BarrierDesc, 2> toDraw{{
            makeBufB(visiblePropsBuf_, rhi::ResourceState::StorageReadWrite,
                     rhi::ResourceState::StorageRead),
            makeBufB(indirectBuf_, rhi::ResourceState::StorageReadWrite,
                     rhi::ResourceState::IndirectArgument),
        }};
        cl.ResourceBarriers(toDraw);
        buffersInDrawRead_ = true;
    }
    return rhi::Result::Success();
}

rhi::Result EcoPropPass::RecordDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                    rhi::Handle<rhi::Buffer> cameraUbo,
                                    rhi::Handle<rhi::Buffer> ecoUbo,
                                    uint32_t viewportWidth, uint32_t viewportHeight) {
    if (!supported_ || propCount_ == 0u || !inputUploadedOnce_ || !buffersInDrawRead_) {
        return rhi::Result::Success();
    }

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

    std::array<rhi::BindingItem, 3> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = ecoUbo;
    items[1].size = sizeof(EcoPropUniformBlock);
    items[2].binding = 2;
    items[2].buffer = visiblePropsBuf_;
    items[2].size = uint64_t{kBucketCount} * kBucketCapacity * sizeof(EcoPropInstanceGpu);

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::Result r = descCache.AcquireStageSplitSet(
        {drawBL_, items, "EcoPropDrawBS"},
        {rhi::ShaderStageFlags::Vertex | rhi::ShaderStageFlags::Fragment, 0, true}, bs);
    if (!r.ok()) return r;

    cl.SetPipeline(drawPso_);
    cl.SetBindingSet(0, bs);
    cl.SetVertexBuffer(0u, meshVb_, 0u);
    cl.SetIndexBuffer(meshIb_, 0u, rhi::IndexFormat::UInt32);
    for (uint32_t b = 0u; b < kBucketCount; ++b) {
        cl.DrawIndexedIndirect(indirectBuf_, uint64_t{b} * 20u, 1u, 20u);
    }
    return rhi::Result::Success();
}

}  // namespace renderer::passes
