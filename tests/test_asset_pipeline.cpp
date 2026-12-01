#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "renderer/assets/gltf_loader.h"
#include "renderer/assets/meshlet_builder.h"
#include "renderer/generated/compiled_shaders.h"
#include "renderer/scene_renderer.h"
#include "rhi/core/rhi.h"
#include "test_framework.h"

using namespace rhi;

namespace {

static void ExpectNoValidationErrors(Device& dev, const char* phase) {
    if (!dev.GetDebugLayer()) return;
    auto diags = dev.GetDebugLayer()->GetRecentDiagnostics();
    uint32_t errCount = 0;
    for (const auto& d : diags) {
        if (d.severity == Severity::Error) {
            std::cerr << "[ValidationError][" << phase << "][" << d.category << "] " << d.message
                      << "\n";
            ++errCount;
        }
    }
    RHI_EXPECT_EQ(errCount, 0u);
}

static ShaderStage ParseStageName(const char* name) {
    const std::string s(name);
    if (s == "Vertex") return ShaderStage::Vertex;
    if (s == "Fragment") return ShaderStage::Fragment;
    if (s == "Compute") return ShaderStage::Compute;
    if (s == "Task") return ShaderStage::Task;
    if (s == "Mesh") return ShaderStage::Mesh;
    return ShaderStage::Vertex;
}

// ============================================================================
// 1. 着色器构建管线产物校验：13 个 GLSL -> SPIR-V 产物全部合法并可创建 Vulkan Shader
// ============================================================================
void TestCompiledShaderCatalogAndReflection() {
    using namespace renderer::compiled_shaders;
    const auto allShaders = GetAllCompiledShaders();
    RHI_EXPECT_EQ(allShaders.size(), 13u);

    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableDebugLayer = true;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    const auto& caps = dev->GetCaps();
    for (const auto& entry : allShaders) {
        RHI_EXPECT(entry.sourceFile != nullptr && std::strlen(entry.sourceFile) > 0);
        RHI_EXPECT(entry.symbolName != nullptr && std::strlen(entry.symbolName) > 0);
        RHI_EXPECT(entry.sourceSha256 != nullptr && std::strlen(entry.sourceSha256) == 64u);
        RHI_EXPECT(entry.spirvBytes.size() >= 20u);
        RHI_EXPECT_EQ(entry.spirvBytes.size() % 4u, 0u);

        uint32_t magic = 0;
        std::memcpy(&magic, entry.spirvBytes.data(), sizeof(magic));
        RHI_EXPECT_EQ(magic, 0x07230203u);

        const ShaderStage stage = ParseStageName(entry.stage);
        if ((stage == ShaderStage::Task && !caps.taskShader) ||
            (stage == ShaderStage::Mesh && !caps.meshShader)) {
            continue;
        }
        if (std::string(entry.symbolName) == "kRayQueryShadowCompSpv" && !caps.rayQuery) {
            continue;
        }

        ShaderDesc sdesc{};
        sdesc.stage = stage;
        sdesc.language = caps.shaderLanguage;
        sdesc.bytecode = entry.spirvBytes;
        sdesc.entryPoint = "main";
        sdesc.debugName = entry.symbolName;
        Handle<Shader> sh{};
        RHI_EXPECT_OK(dev->CreateShader(sdesc, sh));
        RHI_EXPECT(sh.IsValid());
        RHI_EXPECT_OK(dev->Destroy(sh));
    }

    ExpectNoValidationErrors(*dev, "CompiledShaderCatalog");
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

// ============================================================================
// 2. Meshlet 切分算法单测：单位立方体（单簇）+ 高密度球体（多簇、不丢面、包围球与法线锥）
// ============================================================================
void TestMeshletBuilderUnitCubeAndSphere() {
    using namespace renderer::assets;

    // 2.1 单位立方体 -> 精确 1 个 Meshlet (24v, 12t)
    {
        constexpr float h = 0.57735027f;
        const std::array<SceneVertex, 24> verts{{
            {-h, -h,  h,  0,  0,  1, 0, 1}, { h, -h,  h,  0,  0,  1, 1, 1},
            { h,  h,  h,  0,  0,  1, 1, 0}, {-h,  h,  h,  0,  0,  1, 0, 0},
            { h, -h, -h,  0,  0, -1, 0, 1}, {-h, -h, -h,  0,  0, -1, 1, 1},
            {-h,  h, -h,  0,  0, -1, 1, 0}, { h,  h, -h,  0,  0, -1, 0, 0},
            { h, -h,  h,  1,  0,  0, 0, 1}, { h, -h, -h,  1,  0,  0, 1, 1},
            { h,  h, -h,  1,  0,  0, 1, 0}, { h,  h,  h,  1,  0,  0, 0, 0},
            {-h, -h, -h, -1,  0,  0, 0, 1}, {-h, -h,  h, -1,  0,  0, 1, 1},
            {-h,  h,  h, -1,  0,  0, 1, 0}, {-h,  h, -h, -1,  0,  0, 0, 0},
            {-h,  h,  h,  0,  1,  0, 0, 1}, { h,  h,  h,  0,  1,  0, 1, 1},
            { h,  h, -h,  0,  1,  0, 1, 0}, {-h,  h, -h,  0,  1,  0, 0, 0},
            {-h, -h, -h,  0, -1,  0, 0, 1}, { h, -h, -h,  0, -1,  0, 1, 1},
            { h, -h,  h,  0, -1,  0, 1, 0}, {-h, -h,  h,  0, -1,  0, 0, 0},
        }};
        std::array<uint32_t, 36> indices{};
        for (uint32_t f = 0; f < 6; ++f) {
            indices[f * 6 + 0] = f * 4 + 0;
            indices[f * 6 + 1] = f * 4 + 1;
            indices[f * 6 + 2] = f * 4 + 2;
            indices[f * 6 + 3] = f * 4 + 0;
            indices[f * 6 + 4] = f * 4 + 2;
            indices[f * 6 + 5] = f * 4 + 3;
        }
        const MeshletBuildOutput out = BuildMeshlets(verts, indices, 0u);
        RHI_EXPECT_EQ(out.meshlets.size(), 1u);
        RHI_EXPECT_EQ(out.meshlets[0].vertexCount, 24u);
        RHI_EXPECT_EQ(out.meshlets[0].triangleCount, 12u);
        RHI_EXPECT(out.meshlets[0].boundSphere[3] >= 0.99f &&
                   out.meshlets[0].boundSphere[3] <= 1.05f);
        // 立方体六个面法线正反抵消，法线锥必须禁用背面剔除（cutoff >= 1.0）
        RHI_EXPECT(out.meshlets[0].coneApexAndCutoff[3] >= 1.0f);
    }

    // 2.2 高密度 UV 球体（16 x 24 = 768 三角形）-> 多簇切分完整性 + 包围球 + 法线锥有效
    {
        constexpr uint32_t kStacks = 16;
        constexpr uint32_t kSlices = 24;
        constexpr float kPi = 3.14159265359f;
        std::vector<SceneVertex> verts;
        std::vector<uint32_t> indices;
        for (uint32_t i = 0; i <= kStacks; ++i) {
            const float v = static_cast<float>(i) / static_cast<float>(kStacks);
            const float phi = v * kPi;
            for (uint32_t j = 0; j <= kSlices; ++j) {
                const float u = static_cast<float>(j) / static_cast<float>(kSlices);
                const float theta = u * 2.0f * kPi;
                const float nx = std::sin(phi) * std::cos(theta);
                const float ny = std::cos(phi);
                const float nz = std::sin(phi) * std::sin(theta);
                verts.push_back({nx, ny, nz, nx, ny, nz, u, v});
            }
        }
        const uint32_t stride = kSlices + 1;
        for (uint32_t i = 0; i < kStacks; ++i) {
            for (uint32_t j = 0; j < kSlices; ++j) {
                const uint32_t a = i * stride + j;
                const uint32_t b = a + 1;
                const uint32_t c = (i + 1) * stride + j;
                const uint32_t d = c + 1;
                indices.push_back(a); indices.push_back(c); indices.push_back(b);
                indices.push_back(b); indices.push_back(c); indices.push_back(d);
            }
        }

        const uint32_t baseOffset = 100u;
        const MeshletBuildOutput out = BuildMeshlets(verts, indices, baseOffset);
        const uint32_t totalTris = static_cast<uint32_t>(indices.size() / 3u);
        RHI_EXPECT_EQ(totalTris, 768u);
        RHI_EXPECT(out.meshlets.size() >= 12u);

        std::multiset<std::tuple<uint32_t, uint32_t, uint32_t>> expectedTris;
        for (size_t t = 0; t < totalTris; ++t) {
            expectedTris.insert(
                {indices[t * 3 + 0], indices[t * 3 + 1], indices[t * 3 + 2]});
        }

        std::multiset<std::tuple<uint32_t, uint32_t, uint32_t>> rebuiltTris;
        uint32_t validCones = 0;
        for (const auto& m : out.meshlets) {
            RHI_EXPECT(m.vertexCount > 0 && m.vertexCount <= kMaxMeshletVertices);
            RHI_EXPECT(m.triangleCount > 0 && m.triangleCount <= kMaxMeshletTriangles);
            if (m.coneApexAndCutoff[3] < 0.999f) {
                ++validCones;
            }
            // 保守包围球必须包含簇内全部顶点
            for (uint32_t v = 0; v < m.vertexCount; ++v) {
                const uint32_t gIdx = out.vertexIndices[m.vertexOffset + v];
                RHI_EXPECT(gIdx >= baseOffset && gIdx < baseOffset + verts.size());
                const auto& sv = verts[gIdx - baseOffset];
                const float dx = sv.px - m.boundSphere[0];
                const float dy = sv.py - m.boundSphere[1];
                const float dz = sv.pz - m.boundSphere[2];
                const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
                RHI_EXPECT(d <= m.boundSphere[3] + 1e-4f);
            }
            for (uint32_t t = 0; t < m.triangleCount; ++t) {
                const uint32_t packed = out.packedTriangles[m.triangleOffset + t];
                const uint32_t l0 = packed & 0xFFu;
                const uint32_t l1 = (packed >> 8u) & 0xFFu;
                const uint32_t l2 = (packed >> 16u) & 0xFFu;
                RHI_EXPECT(l0 < m.vertexCount && l1 < m.vertexCount && l2 < m.vertexCount);
                const uint32_t i0 = out.vertexIndices[m.vertexOffset + l0] - baseOffset;
                const uint32_t i1 = out.vertexIndices[m.vertexOffset + l1] - baseOffset;
                const uint32_t i2 = out.vertexIndices[m.vertexOffset + l2] - baseOffset;
                rebuiltTris.insert({i0, i1, i2});
            }
        }
        RHI_EXPECT(rebuiltTris == expectedTris);
        // 曲面球体分块后绝大多数 Meshlet 具备紧凑有效法线锥，支持背面剔除
        RHI_EXPECT(validCones >= out.meshlets.size() / 2u);
    }
}

// ============================================================================
// 3. glTF 2.0 / GLB 加载器与内置图像解码器（PNG/BMP/PPM）验证
// ============================================================================
void TestGltfLoaderGlbJsonAndImageCodecs() {
    using namespace renderer::assets;

    // 3.1 加载真实示例 GLB 模型 assets/models/pbr_showcase.glb
    {
        LoadedSceneAsset asset;
        RHI_EXPECT_OK(LoadGltfFromFile("assets/models/pbr_showcase.glb", asset));
        RHI_EXPECT_EQ(asset.primitives.size(), 4u);
        RHI_EXPECT_EQ(asset.materials.size(), 4u);
        RHI_EXPECT_EQ(asset.textures.size(), 8u);
        RHI_EXPECT_EQ(asset.indices.size() / 3u, 888u);
        RHI_EXPECT(asset.meshlets.meshlets.size() >= 15u);

        for (const auto& tex : asset.textures) {
            RHI_EXPECT_EQ(tex.width, 32u);
            RHI_EXPECT_EQ(tex.height, 32u);
            RHI_EXPECT_EQ(tex.rgba8.size(), 32u * 32u * 4u);
        }
        // 所有顶点归一化到单位球内，且法线为单位向量
        for (const auto& v : asset.vertices) {
            const float r = std::sqrt(v.px * v.px + v.py * v.py + v.pz * v.pz);
            RHI_EXPECT(r <= 1.002f);
            const float nl = std::sqrt(v.nx * v.nx + v.ny * v.ny + v.nz * v.nz);
            RHI_EXPECT(nl >= 0.99f && nl <= 1.01f);
        }
    }

    // 3.2 内联 Base64 Data URI .gltf JSON（含缺失 NORMAL 自动生成 + 节点平移/缩放）
    {
        auto encodeBase64 = [](const uint8_t* data, size_t len) -> std::string {
            static constexpr char kTab[] =
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            out.reserve(((len + 2) / 3) * 4);
            for (size_t i = 0; i < len; i += 3) {
                const uint32_t b0 = data[i];
                const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0u;
                const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0u;
                const uint32_t tri = (b0 << 16u) | (b1 << 8u) | b2;
                out.push_back(kTab[(tri >> 18u) & 63u]);
                out.push_back(kTab[(tri >> 12u) & 63u]);
                out.push_back((i + 1 < len) ? kTab[(tri >> 6u) & 63u] : '=');
                out.push_back((i + 2 < len) ? kTab[tri & 63u] : '=');
            }
            return out;
        };
        const std::array<float, 9> triPos{
            0.0f, 0.0f, 0.0f,
            2.0f, 0.0f, 0.0f,
            0.0f, 2.0f, 0.0f,
        };
        const std::string b64 =
            encodeBase64(reinterpret_cast<const uint8_t*>(triPos.data()), sizeof(triPos));

        const std::string gltfJson =
            std::string(R"({
            "asset": { "version": "2.0" },
            "buffers": [{
                "byteLength": 36,
                "uri": "data:application/octet-stream;base64,)") +
            b64 + R"("
            }],
            "bufferViews": [{ "buffer": 0, "byteOffset": 0, "byteLength": 36 }],
            "accessors": [{
                "bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"
            }],
            "meshes": [{
                "primitives": [{ "attributes": { "POSITION": 0 } }]
            }],
            "nodes": [{
                "name": "ShiftedTri",
                "mesh": 0,
                "translation": [1.0, 2.0, 3.0],
                "scale": [2.0, 2.0, 2.0]
            }],
            "scenes": [{ "nodes": [0] }],
            "scene": 0
        })";

        LoadedSceneAsset asset;
        const std::span<const uint8_t> bytes(
            reinterpret_cast<const uint8_t*>(gltfJson.data()), gltfJson.size());
        RHI_EXPECT_OK(LoadGltfFromMemory(bytes, ".", asset));
        RHI_EXPECT_EQ(asset.primitives.size(), 1u);
        RHI_EXPECT_EQ(asset.vertices.size(), 3u);
        RHI_EXPECT_EQ(asset.indices.size(), 3u);
        RHI_EXPECT_EQ(asset.meshlets.meshlets.size(), 1u);
        // 缺失法线时自动按叉积生成 +Z 法线
        for (const auto& v : asset.vertices) {
            RHI_EXPECT(std::abs(v.nz - 1.0f) < 1e-4f);
        }
        // 世界包围球中心应接近 (3, 4, 3)（平移 (1,2,3) + 放大 2 倍后 AABB [1..5, 2..6, 3..3] 中心）
        RHI_EXPECT(std::abs(asset.primitives[0].worldBound.cx - 3.0f) < 1e-3f);
        RHI_EXPECT(std::abs(asset.primitives[0].worldBound.cy - 4.0f) < 1e-3f);
        RHI_EXPECT(std::abs(asset.primitives[0].worldBound.cz - 3.0f) < 1e-3f);
    }

    // 3.3 PPM P6 图像解码验证
    {
        const std::string ppmHeader = "P6\n2 1\n255\n";
        std::vector<uint8_t> ppm(ppmHeader.begin(), ppmHeader.end());
        ppm.insert(ppm.end(), {255, 0, 0, 0, 128, 255});
        LoadedTexture tex;
        RHI_EXPECT_OK(DecodeImageBytes(ppm, tex));
        RHI_EXPECT_EQ(tex.width, 2u);
        RHI_EXPECT_EQ(tex.height, 1u);
        RHI_EXPECT_EQ(tex.rgba8[0], 255u);
        RHI_EXPECT_EQ(tex.rgba8[1], 0u);
        RHI_EXPECT_EQ(tex.rgba8[4], 0u);
        RHI_EXPECT_EQ(tex.rgba8[5], 128u);
        RHI_EXPECT_EQ(tex.rgba8[6], 255u);
        RHI_EXPECT_EQ(tex.rgba8[7], 255u);
    }

    // 3.4 负向契约：不存在文件 / 损坏 JSON / 非法 GLB 魔数均清晰报错
    {
        LoadedSceneAsset bad;
        RHI_EXPECT(!LoadGltfFromFile("assets/models/does_not_exist.glb", bad).ok());
        const std::string junk = "{ invalid json";
        RHI_EXPECT(!LoadGltfFromMemory(
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(junk.data()), junk.size()),
            ".", bad).ok());
        const std::array<uint8_t, 16> badGlb{'g', 'l', 'T', 'F', 99, 0, 0, 0,
                                             16,  0,   0,   0,   0,  0, 0, 0};
        RHI_EXPECT(!LoadGltfFromMemory(badGlb, ".", bad).ok());
    }
}

// 辅助：在真实 Vulkan 设备上离屏渲染并返回 RGBA8 像素数据
static void RenderGltfAndReadback(Device& dev, const renderer::SceneRendererConfig& cfg,
                                  uint32_t width, uint32_t height, uint32_t frames,
                                  std::vector<uint8_t>& outRgba,
                                  renderer::SceneRendererStats& outStats) {
    Handle<Texture> targetTex{};
    TextureDesc td{};
    td.type = TextureType::Texture2D;
    td.format = Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    td.memory = MemoryType::GpuOnly;
    td.debugName = "GltfOffscreenTarget";
    RHI_EXPECT_OK(dev.CreateTexture(td, targetTex));

    const uint64_t readBytes = static_cast<uint64_t>(width) * height * 4u;
    BufferDesc rbDesc{};
    rbDesc.size = readBytes;
    rbDesc.usage = BufferUsage::CopyDst;
    rbDesc.memory = MemoryType::Readback;
    rbDesc.debugName = "GltfReadbackBuf";
    Handle<Buffer> rbBuf{};
    RHI_EXPECT_OK(dev.CreateBuffer(rbDesc, rbBuf));

    renderer::SceneRenderer sr(dev, {}, cfg);
    RHI_EXPECT_OK(sr.Initialize(Format::RGBA8Unorm));
    RHI_EXPECT(sr.IsGltfLoaded());
    RHI_EXPECT(sr.GetTotalMeshletCount() >= 15u);

    SubmissionToken lastTok{};
    for (uint32_t f = 0; f < frames; ++f) {
        RHI_EXPECT_OK(sr.RenderToTexture(f, 1.0f / 60.0f, targetTex, ResourceState::CopySrc,
                                         &lastTok));
    }
    RHI_EXPECT(lastTok.IsValid());
    outStats = sr.GetLastFrameStats();

    Handle<CommandList> rbClH{};
    RHI_EXPECT_OK(
        dev.CreateCommandList({QueueType::Graphics, AutomaticBarrierMode::Disabled}, rbClH));
    CommandList* cl = dev.GetCommandList(rbClH);
    RHI_EXPECT_OK(cl->Begin());
    ReadbackTicket ticket{};
    RHI_EXPECT_OK(dev.GetReadbackManager()->Enqueue(
        *cl, {rbBuf, targetTex, 0, 0, TextureAspect::All, {width, height, 1}, 0, 0}, &ticket));
    RHI_EXPECT_OK(cl->End());

    SubmissionToken rbTok{};
    std::array<CommandList*, 1> subs{cl};
    std::array<SubmissionToken, 1> waits{lastTok};
    RHI_EXPECT_OK(
        dev.GetQueue(QueueType::Graphics)->Submit({subs, waits, "GltfReadback"}, &rbTok));
    RHI_EXPECT_OK(dev.GetReadbackManager()->Register(rbTok, ticket));

    std::vector<std::byte> rawBytes(readBytes);
    RHI_EXPECT_OK(dev.GetReadbackManager()->WaitFor(ticket, rawBytes, 5000000000ull));
    outRgba.resize(readBytes);
    std::memcpy(outRgba.data(), rawBytes.data(), readBytes);

    sr.ShutdownResources();
    RHI_EXPECT_OK(dev.Destroy(rbClH));
    RHI_EXPECT_OK(dev.Destroy(rbBuf));
    RHI_EXPECT_OK(dev.Destroy(targetTex));
    RHI_EXPECT_OK(dev.WaitIdle());
    dev.CollectGarbage();
}

// ============================================================================
// 4. 真实 Vulkan 端到端渲染：glTF 2.0 (888 tris + 8 PNG) + Bindless PBR +
//    逐图元 BLAS/TLAS RayQuery 阴影 + 多簇 Task/Meshlet 与 Vertex 像素一致性
// ============================================================================
void TestVulkanGltfEndToEndHighEndAndConsistency() {
    std::unique_ptr<Device> dev;
    const std::array<QueueType, 2> reqQueues{QueueType::Graphics, QueueType::Compute};
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableDebugLayer = true;
    dd.enableStats = true;
    dd.requestedQueues = reqQueues;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    constexpr uint32_t kW = 192;
    constexpr uint32_t kH = 128;

    renderer::SceneRendererConfig highEndMeshletCfg = renderer::SceneRendererConfig::HighEnd();
    highEndMeshletCfg.gltfModelPath = "assets/models/pbr_showcase.glb";
    highEndMeshletCfg.enableHudOverlay = false;
    highEndMeshletCfg.enableCulledDiagnosticPass = true;
    highEndMeshletCfg.workerContextCount = 2;
    highEndMeshletCfg.useSecondaryInOpaquePass = true;

    std::vector<uint8_t> meshletRtPixels;
    renderer::SceneRendererStats stMeshRt{};
    RenderGltfAndReadback(*dev, highEndMeshletCfg, kW, kH, 4, meshletRtPixels, stMeshRt);

    RHI_EXPECT(stMeshRt.gltfLoaded);
    RHI_EXPECT_EQ(stMeshRt.totalInstances, 4u);
    RHI_EXPECT(stMeshRt.totalMeshlets >= 15u);
    RHI_EXPECT(stMeshRt.descriptorCacheHits > 0u);
    RHI_EXPECT(stMeshRt.resourcePoolBufferHits > 0u);
    RHI_EXPECT(stMeshRt.resourcePoolTextureHits > 0u);
    if (dev->GetCaps().rayTracing && dev->GetCaps().rayQuery) {
        RHI_EXPECT(stMeshRt.rayTracedShadowsActive);
        RHI_EXPECT_EQ(stMeshRt.tlasBuildCount, 1u);
        RHI_EXPECT(stMeshRt.tlasUpdateCount >= 1u);
    }
    if (dev->GetCaps().meshShader && dev->GetCaps().taskShader) {
        RHI_EXPECT(stMeshRt.meshletActive);
    }
    ExpectNoValidationErrors(*dev, "GltfHighEndMeshletRT");

    // 对比 1：关闭 Meshlet，仅使用传统 Vertex PBR 渲染同一 glTF 模型 -> 验证多簇 Task/Meshlet 像素级一致
    if (stMeshRt.meshletActive) {
        renderer::SceneRendererConfig vertexRtCfg = highEndMeshletCfg;
        vertexRtCfg.enableMeshletPipeline = false;

        std::vector<uint8_t> vertexRtPixels;
        renderer::SceneRendererStats stVertRt{};
        RenderGltfAndReadback(*dev, vertexRtCfg, kW, kH, 2, vertexRtPixels, stVertRt);
        RHI_EXPECT(!stVertRt.meshletActive);
        ExpectNoValidationErrors(*dev, "GltfHighEndVertexRT");

        double totalAbsDiff = 0.0;
        uint32_t nonBgPixels = 0;
        for (size_t i = 0; i < meshletRtPixels.size(); i += 4) {
            const int dr = std::abs(int(meshletRtPixels[i + 0]) - int(vertexRtPixels[i + 0]));
            const int dg = std::abs(int(meshletRtPixels[i + 1]) - int(vertexRtPixels[i + 1]));
            const int db = std::abs(int(meshletRtPixels[i + 2]) - int(vertexRtPixels[i + 2]));
            totalAbsDiff += static_cast<double>(dr + dg + db) / 3.0;
            if (meshletRtPixels[i + 0] > 70 || meshletRtPixels[i + 1] > 70 ||
                meshletRtPixels[i + 2] > 100) {
                ++nonBgPixels;
            }
        }
        const double meanDiff = totalAbsDiff / static_cast<double>(kW * kH);
        std::cout << "[AssetPipeline] glTF 888-tri Meshlet(" << stMeshRt.totalMeshlets
                  << " clusters) vs Vertex PBR mean RGB diff = " << meanDiff
                  << " | LitPixels=" << nonBgPixels << "\n";
        RHI_EXPECT(nonBgPixels > 2000u);
        RHI_EXPECT(meanDiff < 1.5);
    }

    // 对比 2：关闭光追阴影 -> 验证逐图元 BLAS/TLAS RayQuery 在真实 glTF 几何上产生清晰阴影衰减
    if (stMeshRt.rayTracedShadowsActive) {
        renderer::SceneRendererConfig noRtCfg = highEndMeshletCfg;
        noRtCfg.enableRayTracedShadows = false;

        std::vector<uint8_t> noRtPixels;
        renderer::SceneRendererStats stNoRt{};
        RenderGltfAndReadback(*dev, noRtCfg, kW, kH, 2, noRtPixels, stNoRt);
        RHI_EXPECT(!stNoRt.rayTracedShadowsActive);
        ExpectNoValidationErrors(*dev, "GltfHighEndNoRT");

        uint32_t shadowedPixels = 0;
        uint32_t unshadowedLitPixels = 0;
        for (size_t i = 0; i < meshletRtPixels.size(); i += 4) {
            const int lumRt = int(meshletRtPixels[i]) + int(meshletRtPixels[i + 1]) +
                              int(meshletRtPixels[i + 2]);
            const int lumNoRt =
                int(noRtPixels[i]) + int(noRtPixels[i + 1]) + int(noRtPixels[i + 2]);
            if (lumNoRt > 180) {
                if (lumNoRt - lumRt > 35) {
                    ++shadowedPixels;
                } else if (std::abs(lumNoRt - lumRt) <= 25) {
                    ++unshadowedLitPixels;
                }
            }
        }
        std::cout << "[AssetPipeline] glTF Multi-BLAS RayQuery Shadow: shadowed=" << shadowedPixels
                  << ", unshadowedLit=" << unshadowedLitPixels << "\n";
        RHI_EXPECT(shadowedPixels > 150u);
        RHI_EXPECT(unshadowedLitPixels > 200u);
    }

    RHI_EXPECT_OK(dev->Shutdown());
}

}  // namespace

int main() {
    std::cout << "[Test] 1. Compiled Shader Catalog & Vulkan CreateShader...\n";
    TestCompiledShaderCatalogAndReflection();

    std::cout << "[Test] 2. Meshlet Builder (Unit Cube & 768-tri UV Sphere)...\n";
    TestMeshletBuilderUnitCubeAndSphere();

    std::cout << "[Test] 3. glTF 2.0 / GLB Loader & Image Decoders...\n";
    TestGltfLoaderGlbJsonAndImageCodecs();

    std::cout << "[Test] 4. Real Vulkan glTF HighEnd (Bindless + Multi-BLAS RT + Multi-Cluster Meshlet)...\n";
    TestVulkanGltfEndToEndHighEndAndConsistency();

    std::cout << "ALL ASSET & SHADER PIPELINE TESTS PASSED!\n";
    return 0;
}
