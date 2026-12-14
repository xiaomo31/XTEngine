#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "renderer/scene_preset.h"
#include "renderer/scene_renderer.h"
#include "renderer/ui/debug_ui.h"
#include "rhi/core/rhi.h"
#include "rhi/platform/platform.h"

namespace {

int gFailures = 0;

#define EXPECT_TRUE(cond, msg)                                                                  \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg) << ")\n";    \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

#define EXPECT_OK(res, msg)                                                                     \
    do {                                                                                        \
        const rhi::Result _r = (res);                                                           \
        if (!_r.ok()) {                                                                         \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg)              \
                      << "): " << _r.message << "\n";                                           \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

struct ReadbackImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

bool RenderAndReadback(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t width,
                       uint32_t height, uint64_t& frameIndex, uint32_t warmupFrames,
                       ReadbackImage& outImg) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "M18TargetTex";

    rhi::Handle<rhi::Texture> tex{};
    if (!device.CreateTexture(td, tex).ok()) return false;

    rhi::SubmissionToken lastTok{};
    for (uint32_t i = 0; i < warmupFrames; ++i) {
        if (!sr.RenderToTexture(frameIndex++, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc,
                                &lastTok)
                 .ok()) {
            (void)device.Destroy(tex);
            return false;
        }
        if (i + 1 < warmupFrames) {
            if (!device.WaitForToken(lastTok, 5000000000ull).ok()) {
                (void)device.Destroy(tex);
                return false;
            }
        }
    }

    const size_t byteSize = static_cast<size_t>(width) * height * 4u;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = byteSize;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "M18ReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M18CopyCL";
    rhi::Handle<rhi::CommandList> clH{};
    if (!device.CreateCommandList(cld, clH).ok()) {
        (void)device.Destroy(rbBuf);
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandList* cl = device.GetCommandList(clH);
    rhi::ReadbackTicket tk{};
    bool ok = cl->Begin().ok() &&
              device.GetReadbackManager()
                  ->Enqueue(*cl,
                            {rbBuf, tex, 0, 0, rhi::TextureAspect::All, {width, height, 1}, 0, 0},
                            &tk)
                  .ok() &&
              cl->End().ok();
    if (ok) {
        std::array<rhi::CommandList*, 1> cls{cl};
        std::array<rhi::SubmissionToken, 1> waits{lastTok};
        rhi::SubmissionToken copyTok{};
        ok = device.GetQueue(rhi::QueueType::Graphics)
                 ->Submit({cls, waits, "M18CopySubmit"}, &copyTok)
                 .ok() &&
             device.GetReadbackManager()->Register(copyTok, tk).ok();
        if (ok) {
            std::vector<std::byte> raw(byteSize);
            ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
            (void)device.WaitForToken(copyTok, 5000000000ull);
            if (ok) {
                outImg.width = width;
                outImg.height = height;
                outImg.rgba.resize(byteSize);
                std::memcpy(outImg.rgba.data(), raw.data(), byteSize);
            }
        }
    }

    (void)device.Destroy(clH);
    (void)device.Destroy(rbBuf);
    (void)device.Destroy(tex);
    device.CollectGarbage();
    return ok;
}

void CheckNoValidationErrors(rhi::Device& dev, const char* phase) {
    if (!dev.GetDebugLayer()) return;
    auto diags = dev.GetDebugLayer()->GetRecentDiagnostics();
    uint32_t errs = 0;
    for (const auto& d : diags) {
        if (d.severity == rhi::Severity::Error) {
            std::cerr << "[ValidationError][" << phase << "] " << d.message << "\n";
            ++errs;
        }
    }
    EXPECT_TRUE(errs == 0u, std::string("Validation errors during ") + phase);
}

double MeanRgbDiff(const ReadbackImage& a, const ReadbackImage& b) {
    if (a.width != b.width || a.height != b.height || a.rgba.size() != b.rgba.size() ||
        a.rgba.empty()) {
        return 0.0;
    }
    double sum = 0.0;
    const size_t n = static_cast<size_t>(a.width) * a.height;
    for (size_t i = 0; i < n; ++i) {
        sum += std::abs(static_cast<int>(a.rgba[i * 4 + 0]) - static_cast<int>(b.rgba[i * 4 + 0]));
        sum += std::abs(static_cast<int>(a.rgba[i * 4 + 1]) - static_cast<int>(b.rgba[i * 4 + 1]));
        sum += std::abs(static_cast<int>(a.rgba[i * 4 + 2]) - static_cast<int>(b.rgba[i * 4 + 2]));
    }
    return sum / (static_cast<double>(n) * 3.0);
}

uint32_t CountChangedPixelsInRect(const ReadbackImage& a, const ReadbackImage& b, uint32_t x0,
                                  uint32_t y0, uint32_t x1, uint32_t y1, int threshold = 10) {
    if (a.width != b.width || a.height != b.height) return 0;
    x1 = std::min(x1, a.width);
    y1 = std::min(y1, a.height);
    uint32_t count = 0;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = x0; x < x1; ++x) {
            const size_t idx = (static_cast<size_t>(y) * a.width + x) * 4u;
            const int d = std::abs(int(a.rgba[idx + 0]) - int(b.rgba[idx + 0])) +
                          std::abs(int(a.rgba[idx + 1]) - int(b.rgba[idx + 1])) +
                          std::abs(int(a.rgba[idx + 2]) - int(b.rgba[idx + 2]));
            if (d > threshold) ++count;
        }
    }
    return count;
}

// ============================================================================
// [M18-1] 即时模式 DebugUiContext 纯交互契约测试（零 GPU 依赖）
// ============================================================================
void TestDebugUiInteractionContract() {
    std::cout << "[M18-1] Testing DebugUiContext immediate-mode widgets, drag, scroll & capture...\n";

    renderer::ui::DebugUiContext ui{};
    bool chkVal = false;
    float sldVal = 0.25f;
    int cycleMode = 1;
    int btnClick = 0;

    auto runFrame = [&](float mx, float my, bool down, bool pressed, bool released,
                        float wheelY = 0.0f) {
        renderer::ui::UiInputState in{};
        in.mouseX = mx;
        in.mouseY = my;
        in.mouseDown = down;
        in.mousePressed = pressed;
        in.mouseReleased = released;
        in.wheelDeltaY = wheelY;
        in.fbWidth = 1280;
        in.fbHeight = 720;
        in.dtSeconds = 1.0f / 60.0f;

        btnClick = 0;
        ui.BeginFrame(in);
        if (ui.BeginPanel("insp", "INSPECTOR", 20.0f, 100.0f, 320.0f, 220.0f)) {
            if (ui.Section("s1", "LIGHTING", true)) {
                (void)ui.Checkbox("c1", "Enable GI", &chkVal);
                (void)ui.SliderFloat("sl1", "Intensity", &sldVal, 0.0f, 2.0f);
                const int d = ui.CycleSelector("cy1", "ToneMap", "AGX");
                if (d != 0) cycleMode += d;
                btnClick = ui.ButtonRow2("b1", "SAVE", false, "b2", "LOAD", false);
                // 额外多塞几行确保触发滚动条
                for (int i = 0; i < 6; ++i) {
                    ui.Label("Extra scrollable row");
                }
            }
        }
        ui.EndPanel();
        ui.EndFrame();
    };

    // 第 1 帧：鼠标在面板外（1000, 500） -> WantsCaptureMouse 必须为 false
    runFrame(1000.0f, 500.0f, false, false, false);
    EXPECT_TRUE(!ui.WantsCaptureMouse(), "Mouse outside panel must not be captured");
    EXPECT_TRUE(ui.GetVertices().size() > 100u, "Panel should emit HUD vertices");

    renderer::ui::DebugUiContext::PanelBounds pb{};
    EXPECT_TRUE(ui.GetPanelBounds("insp", pb), "Panel bounds query should succeed");
    EXPECT_TRUE(!pb.collapsed && std::abs(pb.x - 20.0f) < 1e-3f && std::abs(pb.y - 100.0f) < 1e-3f,
                "Initial panel bounds match defaults");

    // 第 2 帧：悬停在面板内部 -> WantsCaptureMouse 为 true；鼠标滚轮向下滚动内容
    runFrame(100.0f, 180.0f, false, false, false, -1.0f);
    EXPECT_TRUE(ui.WantsCaptureMouse(), "Mouse inside panel must be captured");
    EXPECT_TRUE(ui.GetPanelBounds("insp", pb) && pb.scrollOffset > 1.0f,
                "Mouse wheel down should increase scroll offset");
    // 滚回顶部
    runFrame(100.0f, 180.0f, false, false, false, 5.0f);
    EXPECT_TRUE(ui.GetPanelBounds("insp", pb) && pb.scrollOffset < 1e-3f,
                "Mouse wheel up should clamp scroll back to 0");

    // 计算当前 scale（1280x720 -> min(1280,720)/480 = 1.5）下的精确控件 Y 坐标
    const float sc = 1.5f;
    const float headerH = 16.0f * sc;       // 24
    const float contentTop = 100.0f + headerH + 3.0f * sc;  // 128.5
    const float secH = 13.0f * sc + 2.5f * sc;              // 23.25
    const float chkY = contentTop + secH + 6.0f;            // Checkbox 中心
    const float sldY = contentTop + secH + (13.0f + 2.0f) * sc + 14.0f;  // Slider 中心

    // 点击 Checkbox
    runFrame(120.0f, chkY, true, true, false);
    EXPECT_TRUE(chkVal, "Clicking Checkbox must toggle bool true");
    runFrame(120.0f, chkY, false, false, true);

    // 拖动 Slider 至右端并故意把鼠标移出面板外保持按住（验证焦点保持与最大值钳制）
    runFrame(150.0f, sldY, true, true, false);
    EXPECT_TRUE(ui.IsDraggingWidget(), "Pressing slider must acquire active drag focus");
    runFrame(600.0f, sldY + 120.0f, true, false, false);
    EXPECT_TRUE(ui.IsDraggingWidget() && ui.WantsCaptureMouse(),
                "Dragging slider outside panel keeps capture");
    EXPECT_TRUE(std::abs(sldVal - 2.0f) < 1e-3f, "Dragging past right edge clamps slider to max");
    runFrame(600.0f, sldY + 120.0f, false, false, true);
    EXPECT_TRUE(!ui.IsDraggingWidget(), "Releasing mouse clears active drag focus");

    // 拖动标题栏移动面板
    runFrame(100.0f, 110.0f, true, true, false);
    runFrame(160.0f, 150.0f, true, false, false);
    runFrame(160.0f, 150.0f, false, false, true);
    EXPECT_TRUE(ui.GetPanelBounds("insp", pb), "Panel bounds after drag");
    EXPECT_TRUE(std::abs(pb.x - 80.0f) < 1.5f && std::abs(pb.y - 140.0f) < 1.5f,
                "Dragging title bar moves panel accurately");

    // 点击标题栏右侧折叠按钮
    const float collapseX = pb.x + pb.width - 10.0f * sc;
    const float collapseY = pb.y + 8.0f * sc;
    runFrame(collapseX, collapseY, true, true, false);
    runFrame(collapseX, collapseY, false, false, true);
    EXPECT_TRUE(ui.GetPanelBounds("insp", pb) && pb.collapsed,
                "Clicking header collapse button collapses panel");

    // Toast 显示与超时消失
    ui.ShowToast("SAVED PRESET OK", 1.0f, false);
    const size_t collapsedVertsNoToast = ui.GetVertices().size();
    runFrame(1000.0f, 500.0f, false, false, false);
    EXPECT_TRUE(ui.GetVertices().size() > collapsedVertsNoToast,
                "Active toast adds vertices to UI batch");

    std::cout << "  -> DebugUiContext interaction & capture PASSED (verts="
              << ui.GetVertices().size() << ")\n";
}

// ============================================================================
// [M18-2] ScenePreset JSON 往返序列化、数值钳制与文件 I/O 测试
// ============================================================================
void TestScenePresetJsonRoundTrip() {
    std::cout << "[M18-2] Testing ScenePreset JSON round-trip, clamping & file I/O...\n";

    renderer::SceneRendererConfig orig = renderer::SceneRendererConfig::HighEnd();
    orig.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
    orig.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
    orig.sunAzimuthDeg = 212.5f;
    orig.sunElevationDeg = 28.0f;
    orig.iblIntensity = 1.75f;
    orig.gtaoStrength = 0.62f;
    orig.autoExposureKeyValue = 0.31f;
    orig.bloomIntensity = 0.55f;
    orig.bloomThreshold = 1.15f;
    orig.enableSsr = true;
    orig.ssrIntensity = 1.20f;
    orig.enableRtReflections = true;
    orig.enableLocalLightShadows = true;
    orig.enableGi = true;
    orig.giIntensity = 1.45f;
    orig.enableVolumetricFog = true;
    orig.volumetricFogDensity = 0.024f;
    orig.volumetricFogAnisotropy = 0.72f;
    orig.volumetricFogStrength = 1.35f;
    orig.enableMotionBlur = true;
    orig.motionBlurShutter = 0.90f;
    orig.enableDof = true;
    orig.dofFocusDistance = 12.25f;
    orig.dofFocusRange = 4.5f;
    orig.dofStrength = 0.85f;
    orig.renderScale = 0.75f;
    orig.enableDynamicResolution = true;
    orig.toneMapOperator = renderer::passes::ToneMapOperator::AgXPunchy;
    orig.colorGradingPreset = renderer::passes::ColorGradingPreset::CyberTealOrange;
    orig.colorLutStrength = 0.80f;
    orig.colorTemperature = 0.35f;
    orig.colorTint = -0.15f;
    orig.colorSaturation = 1.25f;
    orig.colorContrast = 1.12f;
    orig.chromaticAberration = 0.42f;
    orig.filmGrainStrength = 0.025f;
    orig.animationPaused = true;
    orig.animationSpeed = 1.75f;
    orig.debugView = renderer::DebugViewMode::RtReflections;
    orig.showProfilerHud = false;

    const std::string json = renderer::SerializeRenderPresetJson(orig);
    EXPECT_TRUE(json.find("\"toneMapOperator\": \"agx-punchy\"") != std::string::npos,
                "JSON contains agx-punchy tone map");
    EXPECT_TRUE(json.find("\"colorGradingPreset\": \"teal-orange\"") != std::string::npos,
                "JSON contains teal-orange LUT preset");

    renderer::SceneRendererConfig loaded{};
    std::string err;
    EXPECT_TRUE(renderer::DeserializeRenderPresetJson(json, loaded, &err),
                "Deserialize valid JSON preset succeeds");
    EXPECT_TRUE(loaded.gltfModelPath == orig.gltfModelPath, "gltfModelPath round-trip");
    EXPECT_TRUE(loaded.hdrEnvironmentPath == orig.hdrEnvironmentPath, "hdrEnvironmentPath round-trip");
    EXPECT_TRUE(std::abs(loaded.sunAzimuthDeg - orig.sunAzimuthDeg) < 1e-2f, "sunAzimuthDeg round-trip");
    EXPECT_TRUE(std::abs(loaded.sunElevationDeg - orig.sunElevationDeg) < 1e-2f, "sunElevationDeg round-trip");
    EXPECT_TRUE(std::abs(loaded.giIntensity - orig.giIntensity) < 1e-3f, "giIntensity round-trip");
    EXPECT_TRUE(std::abs(loaded.volumetricFogDensity - orig.volumetricFogDensity) < 1e-4f,
                "fogDensity round-trip");
    EXPECT_TRUE(loaded.toneMapOperator == orig.toneMapOperator, "toneMapOperator round-trip");
    EXPECT_TRUE(loaded.colorGradingPreset == orig.colorGradingPreset, "colorGradingPreset round-trip");
    EXPECT_TRUE(loaded.debugView == orig.debugView, "debugView round-trip");
    EXPECT_TRUE(loaded.enableRtReflections == orig.enableRtReflections &&
                    loaded.enableLocalLightShadows == orig.enableLocalLightShadows &&
                    loaded.showProfilerHud == orig.showProfilerHud,
                "boolean flags round-trip");

    // 越界值钳制 + 未知键忽略 + 非法 JSON 拒绝
    renderer::SceneRendererConfig clamped{};
    const std::string wildJson =
        R"({"sunElevationDeg": 999.0, "renderScale": 0.1, "unknownNested": {"a": [1,2,3]}, "colorTemperature": -5.0})";
    EXPECT_TRUE(renderer::DeserializeRenderPresetJson(wildJson, clamped, &err),
                "Unknown nested keys and out-of-range values handled gracefully");
    EXPECT_TRUE(clamped.sunElevationDeg <= 85.0f && clamped.renderScale >= 0.5f &&
                    clamped.colorTemperature >= -1.0f,
                "Out-of-range numbers clamped safely");

    renderer::SceneRendererConfig bad{};
    EXPECT_TRUE(!renderer::DeserializeRenderPresetJson("{broken json", bad, &err) && !err.empty(),
                "Malformed JSON rejected with error message");

    // 文件读写往返
    const std::string tmpPath = "build/test_m18_preset_tmp.json";
    EXPECT_TRUE(renderer::SaveRenderPresetFile(tmpPath, orig, &err), "SaveRenderPresetFile succeeds");
    renderer::SceneRendererConfig fromFile{};
    EXPECT_TRUE(renderer::LoadRenderPresetFile(tmpPath, fromFile, &err),
                "LoadRenderPresetFile succeeds");
    EXPECT_TRUE(fromFile.toneMapOperator == orig.toneMapOperator &&
                    std::abs(fromFile.dofFocusDistance - orig.dofFocusDistance) < 1e-2f,
                "File round-trip matches original");
    std::remove(tmpPath.c_str());

    std::cout << "  -> ScenePreset JSON round-trip & file I/O PASSED\n";
}

// ============================================================================
// [M18-3] Vulkan 实机：零重建实时调参（太阳角/调色/雾）+ 交互 UI 合批绘制像素验证
// ============================================================================
void TestVulkanLiveTuningAndUiOverlay(rhi::Device& device) {
    std::cout << "[M18-3] Testing Vulkan zero-rebuild live tuning & interactive UI overlay...\n";

    constexpr uint32_t kW = 384;
    constexpr uint32_t kH = 216;

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
    cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
    cfg.enableHiZOcclusionCulling = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enableSoftShadows = true;
    cfg.enableBloom = true;
    cfg.enableTaa = true;
    cfg.enableSrgbTextures = true;
    cfg.enableMipmaps = true;
    cfg.enableGtao = true;
    cfg.enableAutoExposure = true;
    cfg.enableCsmShadows = true;
    cfg.enableClusteredLighting = true;
    cfg.enableSsr = true;
    cfg.enableRtReflections = true;
    cfg.enableLocalLightShadows = true;
    cfg.enableVolumetricFog = true;
    cfg.enableGi = true;
    cfg.enableMotionBlur = true;
    cfg.enableDof = true;
    cfg.renderScale = 0.75f;
    cfg.toneMapOperator = renderer::passes::ToneMapOperator::AgX;
    cfg.enableHudOverlay = true;
    cfg.showProfilerHud = true;

    renderer::SceneRenderer sr(device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "M18-3 SceneRenderer::Initialize");
    sr.GetCamera().SetPosition(0.0f, 3.2f, 10.5f);
    sr.GetCamera().SetAngles(0.0f, -0.22f);

    uint64_t frameIdx = 0;
    ReadbackImage imgBase{}, imgSunMoved{}, imgGraded{}, imgWithUi{};

    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 4, imgBase), "Render baseline");

    // 1. 零重建实时调节太阳方向（45°/53.4° -> 205°/18°）
    sr.SetSunAngles(205.0f, 18.0f);
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 3, imgSunMoved),
                "Render after SetSunAngles");
    const double sunDiff = MeanRgbDiff(imgBase, imgSunMoved);
    EXPECT_TRUE(sunDiff > 0.35, "Live sun angle adjustment must visibly alter scene lighting/shadows");

    // 2. 零重建实时色彩分级 + 体积雾密度 + LUT 预设热应用（ApplyLivePresetConfig）
    renderer::SceneRendererConfig gradedCfg = sr.GetConfig();
    gradedCfg.colorGradingPreset = renderer::passes::ColorGradingPreset::CyberTealOrange;
    gradedCfg.colorTemperature = 0.65f;
    gradedCfg.colorSaturation = 1.65f;
    gradedCfg.colorContrast = 1.30f;
    gradedCfg.volumetricFogDensity = 0.045f;
    gradedCfg.volumetricFogStrength = 1.8f;
    sr.ApplyLivePresetConfig(gradedCfg);
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 3, imgGraded),
                "Render after ApplyLivePresetConfig");
    const double gradeDiff = MeanRgbDiff(imgSunMoved, imgGraded);
    EXPECT_TRUE(gradeDiff > 2.0,
                "Live color grading + LUT + fog tuning must visibly transform output");

    // 3. 叠加交互式调试 UI 面板顶点（无任何额外 Pass，合批进入 DebugHudPass）
    renderer::ui::DebugUiContext ui{};
    renderer::ui::UiInputState uiIn{};
    uiIn.fbWidth = kW;
    uiIn.fbHeight = kH;
    uiIn.mouseX = 180.0f;
    uiIn.mouseY = 120.0f;
    ui.BeginFrame(uiIn);
    if (ui.BeginPanel("m18_panel", "RHI INSPECTOR", 160.0f, 36.0f, 200.0f, 160.0f)) {
        if (ui.Section("s_lit", "LIGHTING", true)) {
            bool giOn = true;
            float giInt = 1.5f;
            (void)ui.Checkbox("c_gi", "Real-Time GI", &giOn);
            (void)ui.SliderFloat("sl_gi", "GI Intensity", &giInt, 0.0f, 3.0f);
            (void)ui.ButtonRow2("b_s", "SAVE", true, "b_l", "LOAD", false);
        }
    }
    ui.EndPanel();
    ui.ShowToast("PRESET LOADED OK", 2.0f, false);
    ui.EndFrame();

    sr.SetCustomOverlayVertices(ui.GetVertices());
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, imgWithUi),
                "Render with interactive UI overlay");
    const uint32_t uiChangedPx =
        CountChangedPixelsInRect(imgGraded, imgWithUi, 160, 36, 360, 196, 12);
    EXPECT_TRUE(uiChangedPx > 5000u,
                "Interactive Debug UI overlay must draw crisp visible panel inside target rect");

    // 4. 动态 OnResize 稳定性（含交互 UI 顶点）
    sr.OnResize(320, 180);
    ReadbackImage imgResized{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 320, 180, frameIdx, 2, imgResized),
                "Render after OnResize with UI overlay");
    const auto st = sr.GetLastFrameStats();
    EXPECT_TRUE(st.graph.livePasses >= 35u, "Full M17+M16+M18 cinematic graph active");

    sr.ShutdownResources();
    CheckNoValidationErrors(device, "M18-3 Vulkan Live Tuning & UI Overlay");
    std::cout << "  -> Vulkan live tuning & UI overlay PASSED (sunDiff=" << sunDiff
              << ", gradeDiff=" << gradeDiff << ", uiPanelPx=" << uiChangedPx
              << ", LivePasses=" << st.graph.livePasses << ")\n";
}

// ============================================================================
// [M18-4] 平台层文件拖放（FileDrop）热重载链路与 T-07 帧边界清理验证
// ============================================================================
void TestPlatformFileDropChain() {
    std::cout << "[M18-4] Testing platform FileDrop callback chain & T-07 frame clear...\n";

    rhi::platform::WindowDesc wd{};
    wd.width = 640;
    wd.height = 360;
    wd.headlessMaxFrames = 10;
    std::unique_ptr<rhi::platform::WindowHost> host;
    std::unique_ptr<rhi::platform::InputController> input;
    std::unique_ptr<rhi::platform::TextAndClipboardService> textSvc;
    EXPECT_OK(rhi::platform::CreateWindowHost(wd, host), "CreateWindowHost");
    EXPECT_OK(rhi::platform::CreateInputController(input), "CreateInputController");
    EXPECT_OK(rhi::platform::CreateTextAndClipboardService(textSvc),
              "CreateTextAndClipboardService");
    input->AttachWindow(*host);
    textSvc->AttachWindow(*host, input.get());

    const std::array<std::string, 2> dropped{
        "engine/assets/models/animated_robot_showcase.glb",
        "engine/assets/env/studio_sunset.hdr",
    };
    textSvc->SimulateFileDrop(*host, dropped);

    // 下一帧 PollEvents 后应可见且发出 FileDrop 事件
    host->PollEvents();
    const auto got = textSvc->GetDroppedFiles();
    EXPECT_TRUE(got.size() == 2u && got[0] == dropped[0] && got[1] == dropped[1],
                "Dropped glTF & HDR paths delivered on PollEvents");

    // 再下一帧 PollEvents 必须自动清空（T-07）
    host->PollEvents();
    EXPECT_TRUE(textSvc->GetDroppedFiles().empty(),
                "Dropped files automatically cleared on subsequent PollEvents (T-07)");

    std::cout << "  -> Platform FileDrop chain PASSED\n";
}

}  // namespace

int main() {
    std::cout << "=== M18 Interactive Debug UI, Live Tuning, JSON Presets & FileDrop Suite ===\n";

    TestDebugUiInteractionContract();
    TestScenePresetJsonRoundTrip();
    TestPlatformFileDropChain();

    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Vulkan;
    devDesc.enableDebugLayer = true;
    devDesc.framesInFlight = 2;
    devDesc.appName = "TestM18InteractiveDebugUi";
    const std::array<rhi::QueueType, 2> queues{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    devDesc.requestedQueues = queues;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(devDesc, device);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        devDesc.requestedQueues = {};
        r = rhi::CreateDevice(devDesc, device);
    }
    if (!r.ok() || !device) {
        std::cerr << "[SKIP] Vulkan device unavailable: " << r.message << "\n";
        return gFailures == 0 ? 0 : 1;
    }

    std::cout << "[M18] Adapter: " << device->GetAdapterInfo().name
              << " (rayQuery=" << (device->GetCaps().rayQuery ? "on" : "off")
              << ", meshShader=" << (device->GetCaps().meshShader ? "on" : "off") << ")\n";

    TestVulkanLiveTuningAndUiOverlay(*device);

    (void)device->WaitIdle();
    EXPECT_OK(device->Shutdown(), "Device::Shutdown");
    device.reset();

    if (gFailures > 0) {
        std::cerr << "=== M18 SUITE FAILED (" << gFailures << " failures) ===\n";
        return 1;
    }
    std::cout << "=== ALL M18 INTERACTIVE DEBUG UI TESTS PASSED! ===\n";
    return 0;
}
