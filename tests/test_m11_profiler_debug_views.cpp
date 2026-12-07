#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

namespace {

int gPass = 0;
int gFail = 0;

void Check(bool cond, const char* expr, int line) {
    if (cond) {
        ++gPass;
    } else {
        ++gFail;
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

struct PixelStats {
    double meanLuma = 0.0;
    double minLuma = 255.0;
    double maxLuma = 0.0;
    double meanChroma = 0.0;  // mean(max(r,g,b) - min(r,g,b))
};

PixelStats AnalyzePixels(const std::vector<uint8_t>& rgba) {
    PixelStats st{};
    const size_t n = rgba.size() / 4;
    if (n == 0) return st;
    double sumL = 0.0;
    double sumC = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double r = rgba[i * 4 + 0];
        const double g = rgba[i * 4 + 1];
        const double b = rgba[i * 4 + 2];
        const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        const double c = std::max({r, g, b}) - std::min({r, g, b});
        sumL += l;
        sumC += c;
        st.minLuma = std::min(st.minLuma, l);
        st.maxLuma = std::max(st.maxLuma, l);
    }
    st.meanLuma = sumL / static_cast<double>(n);
    st.meanChroma = sumC / static_cast<double>(n);
    return st;
}

double MeanAbsDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    const size_t n = std::min(a.size(), b.size()) / 4;
    if (n == 0) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        sum += std::abs(static_cast<double>(a[i * 4 + 0]) - static_cast<double>(b[i * 4 + 0]));
        sum += std::abs(static_cast<double>(a[i * 4 + 1]) - static_cast<double>(b[i * 4 + 1]));
        sum += std::abs(static_cast<double>(a[i * 4 + 2]) - static_cast<double>(b[i * 4 + 2]));
    }
    return sum / (static_cast<double>(n) * 3.0);
}

bool ReadbackRgba8Texture(rhi::Device& device, rhi::Handle<rhi::Texture> tex, uint32_t w,
                          uint32_t h, std::vector<uint8_t>& outRgba) {
    const uint64_t bytes = static_cast<uint64_t>(w) * h * 4ull;
    outRgba.assign(static_cast<size_t>(bytes), 0u);

    rhi::Handle<rhi::Buffer> rb{};
    if (!device.CreateBuffer({bytes, rhi::BufferUsage::CopyDst, rhi::MemoryType::Readback}, rb)
             .ok()) {
        return false;
    }

    rhi::CommandListDesc clDesc{};
    clDesc.queueType = rhi::QueueType::Graphics;
    clDesc.automaticBarriers = rhi::AutomaticBarrierMode::Enabled;
    clDesc.debugName = "M11ReadbackCL";
    rhi::Handle<rhi::CommandList> clH{};
    if (!device.CreateCommandList(clDesc, clH).ok()) {
        (void)device.Destroy(rb);
        return false;
    }
    rhi::CommandList* cl = device.GetCommandList(clH);
    if (!cl || !cl->Begin().ok()) {
        (void)device.Destroy(clH);
        (void)device.Destroy(rb);
        return false;
    }

    rhi::ReadbackTicket ticket{};
    rhi::ReadbackDesc rbd{rb, tex, 0, 0, rhi::TextureAspect::All, {w, h, 1}, 0, 0};
    if (!device.GetReadbackManager()->Enqueue(*cl, rbd, &ticket).ok()) {
        (void)cl->End();
        (void)device.Destroy(clH);
        (void)device.Destroy(rb);
        return false;
    }

    if (!cl->End().ok()) {
        (void)device.Destroy(clH);
        (void)device.Destroy(rb);
        return false;
    }
    rhi::Queue* q = device.GetQueue(rhi::QueueType::Graphics);
    rhi::SubmissionToken tok{};
    std::span<rhi::CommandList* const> lists(&cl, 1);
    if (!q->Submit({lists, {}, "M11ReadbackSubmit"}, &tok).ok()) {
        (void)device.Destroy(clH);
        (void)device.Destroy(rb);
        return false;
    }
    if (!device.GetReadbackManager()->Register(tok, ticket).ok()) {
        (void)device.Destroy(clH);
        (void)device.Destroy(rb);
        return false;
    }
    std::vector<std::byte> raw(static_cast<size_t>(bytes));
    rhi::Result wr = device.GetReadbackManager()->WaitFor(ticket, raw, 5000000000ull);
    (void)device.WaitForToken(tok, 5000000000ull);
    (void)device.Destroy(clH);
    (void)device.Destroy(rb);
    if (!wr.ok()) return false;

    const size_t copyBytes = std::min(outRgba.size(), raw.size());
    std::memcpy(outRgba.data(), raw.data(), copyBytes);
    return true;
}

void CheckNoValidationErrors(rhi::Device& dev, const char* phase) {
    auto diags = dev.GetDebugLayer()->GetRecentDiagnostics();
    uint32_t errs = 0;
    for (const auto& d : diags) {
        if (d.severity == rhi::Severity::Error) {
            std::cerr << "[ValidationError][" << phase << "] " << d.message << "\n";
            ++errs;
        }
    }
    CHECK(errs == 0u);
}

void TestNullProfilerAndGraphExport() {
    std::cout << "--- [M11-1] Null GpuProfiler + RenderGraph DOT/Mermaid/Trace Export ---\n";
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Null;
    dd.framesInFlight = 2;
    dd.enableStats = true;
    std::unique_ptr<rhi::Device> dev;
    CHECK(rhi::CreateDevice(dd, dev).ok());
    if (!dev) return;

    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {128, 96, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.debugName = "NullM11Target";
    rhi::Handle<rhi::Texture> targetTex{};
    CHECK(dev->CreateTexture(td, targetTex).ok());

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.instanceCount = 16;
    cfg.enableHudOverlay = true;
    cfg.enableCulledDiagnosticPass = true;
    cfg.enableGpuProfiler = true;
    cfg.showProfilerHud = true;

    renderer::SceneRenderer sr(*dev, {}, cfg);
    CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok());
    CHECK(sr.IsGpuProfilerActive());

    // 测试 DebugViewMode 完整循环
    CHECK(sr.GetDebugViewMode() == renderer::DebugViewMode::Final);
    for (uint32_t i = 0; i < static_cast<uint32_t>(renderer::DebugViewMode::Count); ++i) {
        CHECK(static_cast<uint32_t>(sr.GetDebugViewMode()) == i);
        sr.CycleDebugViewMode();
    }
    CHECK(sr.GetDebugViewMode() == renderer::DebugViewMode::Final);

    for (uint64_t f = 0; f < 6; ++f) {
        rhi::SubmissionToken tok{};
        CHECK(sr.RenderToTexture(f, 0.016f, targetTex, rhi::ResourceState::CopySrc, &tok).ok());
    }

    const auto stats = sr.GetLastFrameStats();
    const auto& snap = sr.GetLastGpuProfile();
    CHECK(stats.gpuProfilerActive);
    CHECK(stats.gpuProfileValid);
    CHECK(snap.supported);
    CHECK(snap.valid);
    CHECK(snap.passes.size() >= 4);
    CHECK(snap.totalGpuMs >= 0.0);
    CHECK(snap.spanGpuMs >= 0.0);

    const std::string dot = sr.ExportRenderGraphDot();
    CHECK(dot.find("digraph RenderGraph") != std::string::npos);
    CHECK(dot.find("cluster_batch_") != std::string::npos);
    CHECK(dot.find("[CULLED]") != std::string::npos);
    CHECK(dot.find("->") != std::string::npos);

    const std::string mmd = sr.ExportRenderGraphMermaid();
    CHECK(mmd.find("flowchart LR") != std::string::npos);
    CHECK(mmd.find("-->") != std::string::npos);

    const std::string trace = sr.ExportChromeTraceJson();
    CHECK(trace.find("\"traceEvents\"") != std::string::npos);
    CHECK(trace.find("\"GPU Graphics\"") != std::string::npos);
    CHECK(trace.find("\"ph\":\"X\"") != std::string::npos);
    CHECK(trace.find("PostProcessToneMap") != std::string::npos);

    sr.ShutdownResources();
    CHECK(dev->Destroy(targetTex).ok());
    CHECK(dev->WaitIdle().ok());
    CHECK(dev->Shutdown().ok());
}

std::unique_ptr<rhi::Device> CreateVulkanTestDevice() {
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableDebugLayer = true;
    dd.enableStats = true;
    dd.appName = "test_m11_profiler_debug_views";
    const rhi::QueueType queues[2] = {rhi::QueueType::Graphics, rhi::QueueType::Compute};
    dd.requestedQueues = queues;

    std::unique_ptr<rhi::Device> dev;
    rhi::Result r = rhi::CreateDevice(dd, dev);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        dd.requestedQueues = {};
        r = rhi::CreateDevice(dd, dev);
    }
    if (!r.ok()) {
        std::cout << "[INFO] Vulkan unavailable, skipping Vulkan M11 tests: " << r.message << "\n";
        return nullptr;
    }
    return dev;
}

void TestVulkanGpuProfilerAndExport(rhi::Device& dev) {
    std::cout << "--- [M11-2] Real Vulkan GPU Timestamp Profiler + HUD + Resize + Export ---\n";
    std::cout << "  Adapter: " << dev.GetAdapterInfo().name
              << " | timestampQuery=" << (dev.GetCaps().timestampQuery ? "on" : "off")
              << " | timestampFreqHz=" << dev.GetCaps().timestampFrequencyHz << "\n";

    constexpr uint32_t kW1 = 256;
    constexpr uint32_t kH1 = 160;
    constexpr uint32_t kW2 = 320;
    constexpr uint32_t kH2 = 200;

    auto makeTarget = [&](uint32_t w, uint32_t h, const char* name) {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = {w, h, 1};
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
        td.debugName = name;
        rhi::Handle<rhi::Texture> hTex{};
        CHECK(dev.CreateTexture(td, hTex).ok());
        return hTex;
    };

    rhi::Handle<rhi::Texture> tex1 = makeTarget(kW1, kH1, "M11ProfTarget1");
    rhi::Handle<rhi::Texture> tex2 = makeTarget(kW2, kH2, "M11ProfTarget2");

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.gltfModelPath = "assets/models/gltf_materials_showcase.glb";
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enablePointLights = true;
    cfg.enableSoftShadows = true;
    cfg.enableBloom = true;
    cfg.enableTaa = true;
    cfg.enableSrgbTextures = true;
    cfg.enableMipmaps = true;
    cfg.enableGtao = true;
    cfg.enableAutoExposure = true;
    cfg.enableHudOverlay = true;
    cfg.enableGpuProfiler = true;
    cfg.showProfilerHud = true;

    renderer::SceneRenderer sr(dev, {}, cfg);
    CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok());
    sr.GetCamera().SetPosition(0.0f, 3.0f, 9.2f);
    sr.GetCamera().SetAngles(0.0f, -0.22f);

    rhi::SubmissionToken lastTok{};
    for (uint64_t f = 0; f < 6; ++f) {
        CHECK(sr.RenderToTexture(f, 0.016f, tex1, rhi::ResourceState::CopySrc, &lastTok).ok());
    }
    if (lastTok.IsValid()) {
        CHECK(dev.WaitForToken(lastTok, 5000000000ull).ok());
    }

    // 触发 OnResize 与 Profiler HUD 面板渲染稳定性验证
    sr.OnResize(kW2, kH2);
    for (uint64_t f = 6; f < 11; ++f) {
        CHECK(sr.RenderToTexture(f, 0.016f, tex2, rhi::ResourceState::CopySrc, &lastTok).ok());
    }
    if (lastTok.IsValid()) {
        CHECK(dev.WaitForToken(lastTok, 5000000000ull).ok());
    }
    // 再推进 1 帧收割刚完成的槽位
    CHECK(sr.RenderToTexture(11, 0.016f, tex2, rhi::ResourceState::CopySrc, &lastTok).ok());
    if (lastTok.IsValid()) {
        CHECK(dev.WaitForToken(lastTok, 5000000000ull).ok());
    }

    const auto stats = sr.GetLastFrameStats();
    const auto& snap = sr.GetLastGpuProfile();
    if (dev.GetCaps().timestampQuery) {
        CHECK(sr.IsGpuProfilerActive());
        CHECK(stats.gpuProfilerActive);
        CHECK(snap.supported);
        CHECK(snap.valid);
        CHECK(snap.passes.size() >= 6);
        CHECK(std::isfinite(snap.totalGpuMs) && snap.totalGpuMs >= 0.0);
        CHECK(std::isfinite(snap.spanGpuMs) && snap.spanGpuMs >= 0.0);

        bool hasDepth = false;
        bool hasOpaque = false;
        bool hasPost = false;
        bool hasHud = false;
        std::cout << "  GPU Profile (frame=" << snap.frameIndex << ", total=" << snap.totalGpuMs
                  << "ms, span=" << snap.spanGpuMs << "ms, passes=" << snap.passes.size() << "):\n";
        for (const auto& p : snap.passes) {
            CHECK(std::isfinite(p.durationMs) && p.durationMs >= 0.0);
            if (p.name.find("DepthPrepass") != std::string::npos) hasDepth = true;
            if (p.name.find("OpaqueScenePass") != std::string::npos) hasOpaque = true;
            if (p.name.find("PostProcessToneMap") != std::string::npos) hasPost = true;
            if (p.name.find("DebugHudOverlay") != std::string::npos) hasHud = true;
            std::cout << "    [" << (p.queue == rhi::QueueType::Compute ? "C" : "G") << "] "
                      << p.name << ": " << p.durationMs << "ms\n";
        }
        CHECK(hasDepth);
        CHECK(hasOpaque);
        CHECK(hasPost);
        CHECK(hasHud);

        const std::string trace = sr.ExportChromeTraceJson();
        CHECK(trace.find("\"traceEvents\"") != std::string::npos);
        CHECK(trace.find("OpaqueScenePass") != std::string::npos);
        CHECK(trace.find("PostProcessToneMap") != std::string::npos);
    }

    const std::string dot = sr.ExportRenderGraphDot();
    CHECK(dot.find("digraph RenderGraph") != std::string::npos);
    CHECK(dot.find("OpaqueScenePass") != std::string::npos);
    CHECK(dot.find("PostProcessToneMap") != std::string::npos);

    const std::string mmd = sr.ExportRenderGraphMermaid();
    CHECK(mmd.find("flowchart LR") != std::string::npos);
    CHECK(mmd.find("PostProcessToneMap") != std::string::npos);

    CheckNoValidationErrors(dev, "M11-2 Profiler");
    sr.ShutdownResources();
    CHECK(dev.Destroy(tex1).ok());
    CHECK(dev.Destroy(tex2).ok());
    CHECK(dev.WaitIdle().ok());
}

void TestVulkanDebugViewModes(rhi::Device& dev) {
    std::cout << "--- [M11-3] Real Vulkan 8-Mode DebugViewMode Pixel Verification ---\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 160;

    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kW, kH, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.debugName = "M11DebugViewTarget";
    rhi::Handle<rhi::Texture> targetTex{};
    CHECK(dev.CreateTexture(td, targetTex).ok());

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.gltfModelPath = "assets/models/gltf_materials_showcase.glb";
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enablePointLights = true;
    cfg.enableSoftShadows = true;
    cfg.enableBloom = true;
    cfg.enableTaa = true;
    cfg.enableSrgbTextures = true;
    cfg.enableMipmaps = true;
    cfg.enableGtao = true;
    cfg.enableAutoExposure = false;  // 关闭自动曝光波动以验证 Final 往返一致性
    cfg.enableHudOverlay = false;    // 纯画面像素级比对
    cfg.enableGpuProfiler = true;

    renderer::SceneRenderer sr(dev, {}, cfg);
    CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok());
    sr.GetCamera().SetPosition(0.0f, 3.0f, 8.8f);
    sr.GetCamera().SetAngles(0.0f, -0.24f);

    uint64_t frameIdx = 0;
    auto captureMode = [&](renderer::DebugViewMode mode, std::vector<uint8_t>& outPixels) {
        sr.SetDebugViewMode(mode);
        CHECK(sr.GetDebugViewMode() == mode);
        rhi::SubmissionToken tok{};
        // 渲染 2 帧确保状态完全稳定
        for (int k = 0; k < 2; ++k) {
            CHECK(sr.RenderToTexture(frameIdx++, 0.016f, targetTex, rhi::ResourceState::CopySrc,
                                     &tok)
                      .ok());
            if (tok.IsValid()) {
                CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
            }
        }
        CHECK(ReadbackRgba8Texture(dev, targetTex, kW, kH, outPixels));
    };

    std::vector<uint8_t> pxFinal, pxDepth, pxNormal, pxAlbedo, pxRM, pxShadow, pxAo, pxMeshlet,
        pxFinalAgain;
    captureMode(renderer::DebugViewMode::Final, pxFinal);
    captureMode(renderer::DebugViewMode::Depth, pxDepth);
    captureMode(renderer::DebugViewMode::WorldNormal, pxNormal);
    captureMode(renderer::DebugViewMode::Albedo, pxAlbedo);
    captureMode(renderer::DebugViewMode::RoughnessMetal, pxRM);
    captureMode(renderer::DebugViewMode::Shadow, pxShadow);
    captureMode(renderer::DebugViewMode::AmbientOcclusion, pxAo);
    captureMode(renderer::DebugViewMode::MeshletCluster, pxMeshlet);
    captureMode(renderer::DebugViewMode::Final, pxFinalAgain);

    const PixelStats stFinal = AnalyzePixels(pxFinal);
    const PixelStats stDepth = AnalyzePixels(pxDepth);
    const PixelStats stNormal = AnalyzePixels(pxNormal);
    const PixelStats stAlbedo = AnalyzePixels(pxAlbedo);
    const PixelStats stRM = AnalyzePixels(pxRM);
    const PixelStats stShadow = AnalyzePixels(pxShadow);
    const PixelStats stAo = AnalyzePixels(pxAo);
    const PixelStats stMeshlet = AnalyzePixels(pxMeshlet);

    std::cout << "  FINAL      : meanLuma=" << stFinal.meanLuma << " chroma=" << stFinal.meanChroma << "\n";
    std::cout << "  DEPTH      : meanLuma=" << stDepth.meanLuma << " range=[" << stDepth.minLuma
              << "," << stDepth.maxLuma << "] chroma=" << stDepth.meanChroma << "\n";
    std::cout << "  NORMAL     : meanLuma=" << stNormal.meanLuma << " chroma=" << stNormal.meanChroma << "\n";
    std::cout << "  ALBEDO     : meanLuma=" << stAlbedo.meanLuma << " chroma=" << stAlbedo.meanChroma << "\n";
    std::cout << "  ROUGH-METAL: meanLuma=" << stRM.meanLuma << " chroma=" << stRM.meanChroma << "\n";
    std::cout << "  SHADOW     : meanLuma=" << stShadow.meanLuma << " range=[" << stShadow.minLuma
              << "," << stShadow.maxLuma << "]\n";
    std::cout << "  GTAO-AO    : meanLuma=" << stAo.meanLuma << " range=[" << stAo.minLuma
              << "," << stAo.maxLuma << "]\n";
    std::cout << "  MESHLET    : meanLuma=" << stMeshlet.meanLuma << " chroma=" << stMeshlet.meanChroma << "\n";

    // Depth：严格灰度（低色度）且近远景对比度清晰
    CHECK(stDepth.meanChroma < 2.0);
    CHECK(stDepth.maxLuma - stDepth.minLuma > 40.0);
    CHECK(MeanAbsDiff(pxFinal, pxDepth) > 10.0);

    // WorldNormal：法线 RGB 色彩丰富，且与 Final / Depth 差异显著
    CHECK(stNormal.meanChroma > 12.0);
    CHECK(MeanAbsDiff(pxFinal, pxNormal) > 10.0);
    CHECK(MeanAbsDiff(pxDepth, pxNormal) > 10.0);

    // Albedo：非零反照率且与 Normal / Depth 差异明显
    CHECK(stAlbedo.meanLuma > 10.0);
    CHECK(MeanAbsDiff(pxNormal, pxAlbedo) > 10.0);

    // RoughnessMetal：ORM 通道区分清晰
    CHECK(stRM.meanChroma > 8.0);
    CHECK(MeanAbsDiff(pxAlbedo, pxRM) > 8.0);

    // Shadow & AO：前景与背景/阴影具备明显亮度跨度
    CHECK(stShadow.maxLuma - stShadow.minLuma > 30.0);
    CHECK(stAo.maxLuma - stAo.minLuma > 30.0);
    CHECK(MeanAbsDiff(pxNormal, pxShadow) > 10.0);
    CHECK(MeanAbsDiff(pxNormal, pxAo) > 10.0);

    // MeshletCluster：簇伪彩色具备清晰色度且与 Final / Albedo 区分显著
    CHECK(stMeshlet.meanChroma > 10.0);
    CHECK(MeanAbsDiff(pxFinal, pxMeshlet) > 10.0);
    CHECK(MeanAbsDiff(pxAlbedo, pxMeshlet) > 10.0);

    // 切回 Final 后与原始 Final 基本一致（确认 TAA 历史正确重置、无重影污染）
    const double roundTripDiff = MeanAbsDiff(pxFinal, pxFinalAgain);
    std::cout << "  FINAL round-trip diff=" << roundTripDiff << "\n";
    CHECK(roundTripDiff < 3.0);

    CheckNoValidationErrors(dev, "M11-3 DebugViews");
    sr.ShutdownResources();
    CHECK(dev.Destroy(targetTex).ok());
    CHECK(dev.WaitIdle().ok());
}

}  // namespace

int main() {
    TestNullProfilerAndGraphExport();

    if (auto vkDev = CreateVulkanTestDevice()) {
        TestVulkanGpuProfilerAndExport(*vkDev);
        TestVulkanDebugViewModes(*vkDev);
        CHECK(vkDev->Shutdown().ok());
    }

    std::cout << "=== M11 Profiler & Debug Views Summary: " << gPass << " passed, " << gFail
              << " failed ===\n";
    return (gFail == 0) ? 0 : 1;
}
