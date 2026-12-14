#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/assets/prefab.h"
#include "engine/core/reflect.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"
#include "engine/ui/flex_ui.h"
#include "engine/ui/ttf_sdf_font.h"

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

double MeanRgbDiff(const ReadbackImage& a, const ReadbackImage& b) {
    if (a.width != b.width || a.height != b.height || a.rgba.size() != b.rgba.size() ||
        a.rgba.empty()) {
        return -1.0;
    }
    const size_t nPix = static_cast<size_t>(a.width) * a.height;
    double sum = 0.0;
    for (size_t i = 0; i < nPix; ++i) {
        const size_t o = i * 4u;
        sum += std::abs(int(a.rgba[o + 0]) - int(b.rgba[o + 0]));
        sum += std::abs(int(a.rgba[o + 1]) - int(b.rgba[o + 1]));
        sum += std::abs(int(a.rgba[o + 2]) - int(b.rgba[o + 2]));
    }
    return sum / (static_cast<double>(nPix) * 3.0);
}

bool RenderAndReadback(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t w, uint32_t h,
                       uint64_t& frameIndex, uint32_t numFrames, ReadbackImage& outImg) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {w, h, 1u};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "E12TestTarget";
    rhi::Handle<rhi::Texture> targetTex{};
    if (!device.CreateTexture(td, targetTex).ok()) return false;

    for (uint32_t i = 0; i < numFrames; ++i) {
        rhi::SubmissionToken tok{};
        const rhi::Result rr = sr.RenderToTexture(frameIndex++, 0.0167f, targetTex,
                                                  rhi::ResourceState::CopySrc, &tok);
        if (!rr.ok() || !device.WaitForToken(tok, 5000000000ull).ok()) {
            (void)device.Destroy(targetTex);
            return false;
        }
    }

    const size_t bytes = static_cast<size_t>(w) * h * 4u;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = bytes;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "E12ReadbackBuf";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(targetTex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E12ReadbackCL";
    rhi::Handle<rhi::CommandList> clH{};
    bool ok = device.CreateCommandList(cld, clH).ok();
    if (ok) {
        rhi::CommandList* cl = device.GetCommandList(clH);
        rhi::ReadbackTicket tk{};
        ok = cl && cl->Begin().ok() &&
             device.GetReadbackManager()
                 ->Enqueue(*cl,
                           {rbBuf, targetTex, 0, 0, rhi::TextureAspect::All, {w, h, 1u}, 0, 0},
                           &tk)
                 .ok() &&
             cl->End().ok();
        if (ok) {
            rhi::SubmissionToken tok{};
            std::array<rhi::CommandList*, 1> sub{cl};
            ok = device.GetQueue(rhi::QueueType::Graphics)
                     ->Submit({sub, {}, "E12Readback"}, &tok)
                     .ok() &&
                 device.GetReadbackManager()->Register(tok, tk).ok();
            if (ok) {
                std::vector<std::byte> raw(bytes);
                ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
                (void)device.WaitForToken(tok, 5000000000ull);
                if (ok) {
                    outImg.width = w;
                    outImg.height = h;
                    outImg.rgba.resize(bytes);
                    std::memcpy(outImg.rgba.data(), raw.data(), bytes);
                }
            }
        }
    }

    if (clH.IsValid()) (void)device.Destroy(clH);
    (void)device.Destroy(rbBuf);
    (void)device.Destroy(targetTex);
    return ok;
}

// 1. UTF-8 Decoder, TrueType SDF Rasterizer & Dynamic LRU Atlas Eviction Stress Test
void TestUtf8TrueTypeAndLruEviction() {
    using namespace engine::ui;
    std::cout << "[E12] 1/4 Verifying UTF-8 Decoder, TrueType SDF Rasterizer & LRU Atlas Eviction...\n";

    // 1a. Valid UTF-8 (ASCII + 2-byte + 3-byte CJK + 4-byte emoji)
    const std::string mixed = "日落海岛港口 ABC é \xF0\x9F\x8C\x8A";
    const auto cps = DecodeUtf8All(mixed);
    EXPECT_TRUE(cps.size() == 14u, "Decoded exact 14 Unicode codepoints from mixed UTF-8");
    EXPECT_TRUE(cps[0] == 0x65E5u && cps[1] == 0x843Du && cps[5] == 0x53E3u,
                "CJK codepoints '日','落','口' decoded accurately");
    EXPECT_TRUE(cps[11] == 0x00E9u, "2-byte Latin 'é' decoded accurately");
    EXPECT_TRUE(cps[13] == 0x1F30Au, "4-byte emoji U+1F30A decoded accurately");

    // 1b. Malformed / truncated UTF-8 must never crash or infinite-loop
    const std::string bad("\xC0\xAF\xE6\x97\xFF\x80\xF4\x90\x80\x80", 10);
    const auto badCps = DecodeUtf8All(bad);
    EXPECT_TRUE(!badCps.empty(), "Malformed UTF-8 safely produced replacement codepoints");
    for (uint32_t cp : badCps) {
        EXPECT_TRUE(cp == 0xFFFDu || cp < 0x80u, "Invalid UTF-8 sequences replaced with U+FFFD");
    }

    // 1c. TrueType system font discovery + SDF distance field contrast check
    SdfFontAtlas fullAtlas{};
    const uint32_t fontCount = fullAtlas.LoadDefaultSystemFonts();
    std::cout << "  Loaded " << fontCount << " TrueType system font(s):";
    for (const auto& fn : fullAtlas.GetLoadedFontNames()) std::cout << " [" << fn << "]";
    std::cout << "\n";

    const SdfGlyphMetrics& gA = fullAtlas.AcquireGlyph('A');
    const SdfGlyphMetrics& gRi = fullAtlas.AcquireGlyph(0x65E5u);  // '日'
    const SdfGlyphMetrics& gGang = fullAtlas.AcquireGlyph(0x6E2Fu);  // '港'
    EXPECT_TRUE(gA.hasVisiblePixels && gRi.hasVisiblePixels && gGang.hasVisiblePixels,
                "Latin 'A' and CJK '日','港' rasterized with visible SDF pixels");
    EXPECT_TRUE(gA.u0 > 0.0f && gA.u0 < gA.u1 && gA.u1 < 1.0f, "Glyph UV strictly inside (0,1)");

    // Inspect SDF texels of '港' cell to verify true inside (>165) & outside (<90) signed distance gradient
    const uint32_t atlasSz = fullAtlas.GetAtlasSize();
    const uint32_t cellSz = fullAtlas.GetCellSize();
    const uint32_t gridDim = atlasSz / cellSz;
    const uint32_t col = gGang.slotIndex % gridDim;
    const uint32_t row = gGang.slotIndex / gridDim;
    const auto pix = fullAtlas.GetPixels();
    uint8_t minVal = 255u, maxVal = 0u;
    for (uint32_t y = 0; y < cellSz; ++y) {
        for (uint32_t x = 0; x < cellSz; ++x) {
            const uint8_t v =
                pix[static_cast<size_t>(row * cellSz + y) * atlasSz + (col * cellSz + x)];
            minVal = std::min(minVal, v);
            maxVal = std::max(maxVal, v);
        }
    }
    std::cout << "  CJK '港' SDF cell range: [" << int(minVal) << ", " << int(maxVal)
              << "] (fromTrueType=" << (gGang.fromTrueType ? "yes" : "fallback") << ")\n";
    EXPECT_TRUE(minVal < 64u && maxVal > 165u,
                "SDF cell exhibits crisp signed distance gradient across 0.5 (128) boundary");

    // 1d. Small 128x128 (16-slot) LRU eviction stress test with 48 distinct Chinese/English chars
    SdfFontAtlasConfig smallCfg{};
    smallCfg.atlasSize = 128u;
    smallCfg.cellSize = 32u;
    smallCfg.padPixels = 4u;
    SdfFontAtlas lruAtlas(smallCfg);
    (void)lruAtlas.LoadDefaultSystemFonts();

    const std::string stress48 =
        "日落海岛港口测试矢量字体动态淘汰缓存引擎架构组件预制体覆写传播渲染管线"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    const auto stressCps = DecodeUtf8All(stress48);
    EXPECT_TRUE(stressCps.size() >= 48u, "Stress set has >= 48 distinct codepoints");
    for (uint32_t cp : stressCps) {
        const auto& gm = lruAtlas.AcquireGlyph(cp);
        EXPECT_TRUE(gm.u0 > 0.0f && gm.u1 <= 1.0f, "Evicting atlas always yields valid UV");
    }
    const auto st = lruAtlas.GetStats();
    std::cout << "  LRU Stress (16-slot atlas fed " << stressCps.size()
              << " chars): active=" << st.activeGlyphs << "/" << st.capacity
              << " evictions=" << st.evictionCount << " misses=" << st.cacheMisses << "\n";
    EXPECT_TRUE(st.capacity == 16u && st.activeGlyphs == 16u, "LRU atlas bounded to 16 slots");
    EXPECT_TRUE(st.evictionCount >= 32u, "LRU evicted >= 32 oldest glyphs smoothly");

    // Re-acquiring an early evicted glyph ('日') must cleanly re-rasterize with zero crash
    const uint64_t evBefore = lruAtlas.GetStats().evictionCount;
    const auto& reAcq = lruAtlas.AcquireGlyph(0x65E5u);
    EXPECT_TRUE(reAcq.hasVisiblePixels && lruAtlas.GetStats().evictionCount == evBefore + 1u,
                "Evicted CJK glyph cleanly re-acquired via LRU");
}

// 2. Flex Elastic Layout Solver, SafeAreaInsets, Hit-Testing & Single-DrawCall Vertex Batching
void TestFlexLayoutAndSingleDrawCallBatch() {
    using namespace engine::ui;
    std::cout << "[E12] 2/4 Verifying Flex Elastic Layout, SafeAreaInsets & Single-DrawCall UI...\n";

    SdfFontAtlas font{};
    (void)font.LoadDefaultSystemFonts();

    constexpr float kW = 1280.0f;
    constexpr float kH = 720.0f;
    const SafeAreaInsets safe{32.0f, 24.0f, 32.0f, 28.0f};

    auto root = UiCanvas::MakePanel("root", FlexDirection::Row, {0.06f, 0.10f, 0.16f, 0.90f},
                                    16.0f, 12.0f, 10.0f);
    root.style.anchor = FlexAnchor::BottomCenter;
    root.style.width = 600.0f;
    root.style.height = 64.0f;
    root.style.align = FlexAlign::Center;

    auto title = UiCanvas::MakeLabel("lbl", "日落海岛港口 Sunset Harbor", 20.0f);
    title.style.flexGrow = 1.0f;
    auto btn = UiCanvas::MakeButton("btn_go", "生成预制体", 16.0f);
    btn.style.width = 140.0f;
    btn.style.height = 36.0f;

    root.AddChild(std::move(title));
    root.AddChild(std::move(btn));

    // Layout first to know exact button center, then click inside button!
    ComputeFlexLayout(root, kW, kH, safe, &font);

    EXPECT_TRUE(root.computedRect.x >= safe.left &&
                    root.computedRect.x + root.computedRect.w <= kW - safe.right + 0.5f,
                "Root clamped horizontally inside SafeAreaInsets");
    EXPECT_TRUE(std::fabs((root.computedRect.y + root.computedRect.h) - (kH - safe.bottom)) < 0.5f,
                "BottomCenter root sits flush on bottom SafeAreaInset");
    EXPECT_TRUE(std::fabs(root.computedRect.x - 0.5f * (kW - 600.0f)) < 0.5f,
                "BottomCenter root horizontally centered");

    const UiRect& rLbl = root.children[0].computedRect;
    const UiRect& rBtn = root.children[1].computedRect;
    // Inner width = 600 - 32 = 568; gap = 10; btn = 140 => flexGrow label gets 568 - 10 - 140 = 418!
    EXPECT_TRUE(std::fabs(rLbl.w - 418.0f) < 1.0f, "flexGrow=1 label absorbed exact free main width");
    EXPECT_TRUE(std::fabs(rBtn.w - 140.0f) < 0.5f && std::fabs(rBtn.h - 36.0f) < 0.5f,
                "Fixed button retained exact 140x36 dimensions");
    EXPECT_TRUE(std::fabs(rBtn.x - (rLbl.x + rLbl.w + 10.0f)) < 0.5f,
                "Exact 10px Flex gap between row children");

    // Click center of button & emit vertices into a single HudVertex vector
    UiPointerState ptr{};
    ptr.x = rBtn.x + 0.5f * rBtn.w;
    ptr.y = rBtn.y + 0.5f * rBtn.h;
    ptr.down = true;
    ptr.justPressed = true;

    std::vector<renderer::passes::HudVertex> verts;
    std::vector<std::string> clickedIds;
    bool captured = false;
    UiCanvas::EvaluateAndEmit(root, font, kW, kH, safe, ptr, verts, &clickedIds, &captured);

    EXPECT_TRUE(captured, "Pointer over Flex button captured input");
    EXPECT_TRUE(clickedIds.size() == 1u && clickedIds[0] == "btn_go",
                "Flex button click fired with exact id 'btn_go'");

    uint32_t positiveUVerts = 0u, negativeUVerts = 0u;
    for (const auto& v : verts) {
        if (v.u < 0.0f) ++negativeUVerts;
        else ++positiveUVerts;
    }
    EXPECT_TRUE(positiveUVerts > 0u && negativeUVerts > 0u,
                "Single HudVertex batch contains both solid UI quads (u>=0) and SDF text (u<0)");
    std::cout << "  Flex UI batch: " << verts.size() << " verts (" << positiveUVerts
              << " rect + " << negativeUVerts << " SDF glyph verts in 1 DrawCall)\n";
}

// 3. ENG-C-14: .prefab.json Hierarchy, Reflection #21, Scene Round-Trip & Prototype Propagation
void TestPrefabHierarchyAndOverridePropagation() {
    using namespace engine;
    using namespace engine::ecs;
    using namespace engine::assets;

    std::cout << "[E12] 3/4 Verifying Prefab Hierarchy, Reflection #21 & Override Propagation (ENG-C-14)...\n";

    auto& reg = reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();
    EXPECT_TRUE(reg.GetComponents().size() >= 21u,
                "ReflectionRegistry registers >= 21 built-in components");
    const auto* pfCi = reg.FindComponent("PrefabInstanceComponent");
    EXPECT_TRUE(pfCi != nullptr && pfCi->fields.size() == 3u,
                "PrefabInstanceComponent reflected with 3 fields");

    // Mount VFS to workspace root + temp scratch output dir
    Vfs vfs;
    vfs.Mount("assets://", ".");
    vfs.Mount("game://", "games/sunset_harbor/content");
    const std::string scratchDir = "build/e12_prefab_test_tmp";
    std::filesystem::create_directories(scratchDir);
    vfs.Mount("user://", scratchDir);

    const std::string lanternPath = "game://prefabs/harbor_lantern.prefab.json";
    PrefabAsset lanternProto{};
    std::string err;
    EXPECT_TRUE(LoadPrefabFromVfs(vfs, lanternPath, lanternProto, &err),
                "Loaded shipped games/sunset_harbor/content/prefabs/harbor_lantern.prefab.json via VFS");
    EXPECT_TRUE(lanternProto.nodes.size() == 2u, "HarborLantern prefab has 2-level hierarchy");

    World world;
    std::vector<EntityId> spawnedA, spawnedB;
    const EntityId rootA = InstantiatePrefab(
        world, lanternProto, lanternPath, {2.0f, 1.5f, -3.0f},
        "{\"MeshRendererComponent\":{\"color\":[0.15,0.90,0.95,1.0]}}", &spawnedA);
    const EntityId rootB =
        InstantiatePrefab(world, lanternProto, lanternPath, {-5.0f, 1.5f, 4.0f}, {}, &spawnedB);

    EXPECT_TRUE(rootA != kInvalidEntity && rootB != kInvalidEntity && spawnedA.size() == 2u &&
                    spawnedB.size() == 2u,
                "Instantiated two 2-node HarborLantern hierarchies");
    EXPECT_TRUE(world.GetParent(spawnedA[1]) == rootA && world.GetParent(spawnedB[1]) == rootB,
                "Parent-child hierarchy preserved on both prefab instances");

    // Customize Lantern B's child globe light intensity & capture minimal reflection diff
    auto* lightB = world.TryGet<LightComponent>(spawnedB[1]);
    EXPECT_TRUE(lightB != nullptr, "Lantern B child globe has LightComponent");
    lightB->intensity = 22.0f;
    EXPECT_TRUE(RefreshSubtreeOverrides(world, rootB, lanternProto) == 2u,
                "Refreshed reflection overrides on Lantern B subtree");

    const auto* pfA = world.TryGet<PrefabInstanceComponent>(rootA);
    const auto* pfBChild = world.TryGet<PrefabInstanceComponent>(spawnedB[1]);
    EXPECT_TRUE(pfA != nullptr && pfA->overridesJson.find("color") != std::string::npos &&
                    pfA->overridesJson.find("materialSlot") == std::string::npos,
                "Lantern A root overridesJson stores ONLY modified fields (minimal diff)");
    EXPECT_TRUE(pfBChild != nullptr && pfBChild->overridesJson.find("intensity") != std::string::npos &&
                    pfBChild->overridesJson.find("range") == std::string::npos,
                "Lantern B child overridesJson stores ONLY modified intensity (minimal diff)");

    // Scene JSON round-trip preserves PrefabInstanceComponent & overridesJson 100%
    const std::string sceneJson = world.SerializeSceneJson();
    World restored;
    EXPECT_TRUE(restored.DeserializeSceneJson(sceneJson, &err),
                ".scene.json round-trip with PrefabInstanceComponent succeeded");

    // Modify Prototype:
    //  - Root: materialSlot 1 -> 3, scale -> [0.32, 2.40, 0.32]
    //  - Child Globe: light range 14 -> 28, light intensity 10.5 -> 19.0
    PrefabAsset updatedProto = lanternProto;
    for (auto& [cn, cj] : updatedProto.nodes[0].components) {
        if (cn == "MeshRendererComponent") {
            cj = "{\"meshId\":2,\"materialSlot\":3,\"color\":[0.34,0.26,0.18,1],\"visible\":true,"
                 "\"meshAssetPath\":\"\"}";
        } else if (cn == "TransformComponent") {
            cj = "{\"position\":[0,0,0],\"rotation\":[0,0,0,1],\"scale\":[0.32,2.40,0.32]}";
        }
    }
    for (auto& [cn, cj] : updatedProto.nodes[1].components) {
        if (cn == "LightComponent") {
            cj = "{\"kind\":0,\"color\":[1.0,0.74,0.34],\"intensity\":19.0,\"range\":28.0,"
                 "\"innerConeDeg\":25,\"outerConeDeg\":45,\"enabled\":true}";
        }
    }

    // ENG-C-14: Sync updated prototype across restored scene
    const uint32_t syncedNodes = SyncPrototypeToWorld(restored, updatedProto, lanternPath);
    EXPECT_TRUE(syncedNodes == 4u, "Synced all 4 prefab instance nodes across restored scene");

    // Verify both instances received non-overridden prototype edits while keeping overrides 100%!
    int checkedRoots = 0;
    int checkedGlobes = 0;
    restored.ForEach<PrefabInstanceComponent>(
        [&](EntityId e, const PrefabInstanceComponent& pf) {
            if (pf.prefabNodeIndex == 0u) {
                ++checkedRoots;
                const auto* tr = restored.TryGet<TransformComponent>(e);
                const auto* mr = restored.TryGet<MeshRendererComponent>(e);
                EXPECT_TRUE(tr && mr, "Restored root has Transform + MeshRenderer");
                // Non-overridden prototype changes propagated to BOTH roots!
                EXPECT_TRUE(mr->materialSlot == 3u,
                            "ENG-C-14: Prototype materialSlot=3 propagated to instance");
                EXPECT_TRUE(std::fabs(tr->scale.y - 2.40f) < 1e-3f,
                            "ENG-C-14: Prototype scale.y=2.40 propagated to instance");

                if (tr->position.x > 0.0f) {
                    // Lantern A: kept world position (2,1.5,-3) AND custom cyan color override!
                    EXPECT_TRUE(std::fabs(tr->position.x - 2.0f) < 1e-3f &&
                                    std::fabs(tr->position.z - (-3.0f)) < 1e-3f,
                                "ENG-C-14: Lantern A position override preserved");
                    EXPECT_TRUE(std::fabs(mr->color[0] - 0.15f) < 1e-2f &&
                                    std::fabs(mr->color[1] - 0.90f) < 1e-2f &&
                                    std::fabs(mr->color[2] - 0.95f) < 1e-2f,
                                "ENG-C-14: Lantern A custom color override 100% preserved");
                } else {
                    // Lantern B: kept world position (-5,1.5,4) and prototype brown color
                    EXPECT_TRUE(std::fabs(tr->position.x - (-5.0f)) < 1e-3f &&
                                    std::fabs(tr->position.z - 4.0f) < 1e-3f,
                                "ENG-C-14: Lantern B position override preserved");
                }
            } else if (pf.prefabNodeIndex == 1u) {
                ++checkedGlobes;
                const auto* lt = restored.TryGet<LightComponent>(e);
                EXPECT_TRUE(lt != nullptr, "Restored child globe has LightComponent");
                // Non-overridden range=28 propagated to BOTH globes!
                EXPECT_TRUE(std::fabs(lt->range - 28.0f) < 1e-3f,
                            "ENG-C-14: Prototype Light.range=28 propagated to child globe");
                const EntityId par = restored.GetParent(e);
                const auto* pTr = restored.TryGet<TransformComponent>(par);
                if (pTr && pTr->position.x < 0.0f) {
                    // Lantern B child kept overridden intensity = 22.0!
                    EXPECT_TRUE(std::fabs(lt->intensity - 22.0f) < 1e-3f,
                                "ENG-C-14: Lantern B child overridden intensity=22.0 preserved");
                } else {
                    // Lantern A child (un-overridden) received prototype intensity = 19.0!
                    EXPECT_TRUE(std::fabs(lt->intensity - 19.0f) < 1e-3f,
                                "ENG-C-14: Lantern A child non-overridden intensity updated to 19.0");
                }
            }
        });
    EXPECT_TRUE(checkedRoots == 2 && checkedGlobes == 2,
                "Verified all 2 roots and 2 child globes after prototype sync");

    // Capture live subtree -> SavePrefabToVfs -> LoadPrefabFromVfs round-trip
    const PrefabAsset captured =
        CaptureEntitySubtreeAsPrefab(world, rootA, "CapturedLantern", true);
    EXPECT_TRUE(SavePrefabToVfs(vfs, "user://captured_lantern.prefab.json", captured, &err),
                "Saved captured subtree to user://captured_lantern.prefab.json");
    PrefabAsset reloaded{};
    EXPECT_TRUE(LoadPrefabFromVfs(vfs, "user://captured_lantern.prefab.json", reloaded, &err),
                "Reloaded saved .prefab.json via VFS");
    EXPECT_TRUE(reloaded.name == "CapturedLantern" && reloaded.nodes.size() == 2u,
                "Reloaded prefab retained exact name and 2-node hierarchy");

    std::error_code ec;
    std::filesystem::remove_all(scratchDir, ec);
}

// 4. Real Vulkan GPU End-to-End Single-DrawCall Bilingual SDF UI & Dynamic Atlas Re-upload
void TestVulkanGpuSdfUiRendering() {
    using namespace engine::ui;
    std::cout << "[E12] 4/4 Verifying Real Vulkan GPU Single-DrawCall SDF Bilingual UI & Dynamic Re-upload...\n";

    std::unique_ptr<rhi::Device> device;
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    const rhi::Result cr = rhi::CreateDevice(dd, device);
    if (!cr.ok() || !device) {
        std::cerr << "[FAIL] Vulkan device unavailable: " << cr.message << "\n";
        ++gFailures;
        return;
    }
    std::cout << "  Vulkan Device: " << device->GetAdapterInfo().name << "\n";

    renderer::SceneRendererConfig cfg{};
    cfg.instanceCount = 8u;
    cfg.enableHudOverlay = true;
    cfg.enableGpuProfiler = false;
    cfg.showProfilerHud = false;
    cfg.enableBloom = false;
    cfg.enableTaa = false;

    renderer::SceneRenderer sr(*device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "SceneRenderer::Initialize");
    sr.SetSuppressDefaultHudPanel(true);

    SdfFontAtlas font{};
    (void)font.LoadDefaultSystemFonts();

    uint64_t frameIndex = 1u;
    constexpr uint32_t kW = 640u;
    constexpr uint32_t kH = 360u;

    // 4a. Baseline 3D frame without SDF Flex UI
    sr.SetCustomOverlayVertices({});
    ReadbackImage imgBase{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 2u, imgBase),
                "Rendered baseline 3D frame without Flex/SDF UI");

    // 4a-2. Panel-only frame (same dark panel, NO SDF text) to isolate pure SDF glyph pixel delta
    auto uiPanelOnly = UiCanvas::MakePanel("gpu_card", FlexDirection::Column,
                                           {0.05f, 0.09f, 0.16f, 0.92f}, 20.0f, 16.0f, 10.0f);
    uiPanelOnly.style.anchor = FlexAnchor::Center;
    uiPanelOnly.style.width = 480.0f;
    uiPanelOnly.style.height = 148.0f;
    std::vector<renderer::passes::HudVertex> vertsPanelOnly;
    UiCanvas::EvaluateAndEmit(uiPanelOnly, font, static_cast<float>(kW), static_cast<float>(kH),
                              {16.0f, 16.0f, 16.0f, 16.0f}, {}, vertsPanelOnly);
    sr.SetCustomOverlayVertices(vertsPanelOnly);
    ReadbackImage imgPanelOnly{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 2u, imgPanelOnly),
                "Rendered Flex panel-only reference frame");

    // 4b. Single-DrawCall Bilingual Chinese/English Flex UI + SDF Vector Font
    auto uiRoot = UiCanvas::MakePanel("gpu_card", FlexDirection::Column,
                                      {0.05f, 0.09f, 0.16f, 0.92f}, 20.0f, 16.0f, 10.0f);
    uiRoot.style.anchor = FlexAnchor::Center;
    uiRoot.style.width = 480.0f;
    uiRoot.style.height = 148.0f;
    uiRoot.AddChild(UiCanvas::MakeLabel("gpu_zh", "日落海岛港口  SUNSET HARBOR", 28.0f,
                                        {1.0f, 0.94f, 0.65f, 1.0f}));
    uiRoot.AddChild(UiCanvas::MakeProgressBar("gpu_prog", 0.72f, 14.0f,
                                              {0.28f, 0.88f, 0.98f, 1.0f}));
    uiRoot.AddChild(UiCanvas::MakeButton("gpu_btn", "生成灯笼预制体  SPAWN PREFAB", 22.0f,
                                         {0.18f, 0.38f, 0.28f, 0.96f}));

    std::vector<renderer::passes::HudVertex> verts1;
    UiCanvas::EvaluateAndEmit(uiRoot, font, static_cast<float>(kW), static_cast<float>(kH),
                              {16.0f, 16.0f, 16.0f, 16.0f}, {}, verts1);
    EXPECT_TRUE(font.IsDirty(), "SdfFontAtlas marked dirty after rasterizing Chinese/Latin glyphs");
    sr.UpdateSdfFontAtlas(font.GetAtlasSize(), font.GetAtlasSize(), font.GetPixels());
    font.ClearDirty();
    sr.SetCustomOverlayVertices(verts1);

    ReadbackImage imgSdf1{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 2u, imgSdf1),
                "Rendered single-DrawCall Bilingual Chinese/English SDF Flex UI");

    const double diffSdfVsBase = MeanRgbDiff(imgBase, imgSdf1);
    const double diffTextVsPanel = MeanRgbDiff(imgPanelOnly, imgSdf1);
    std::cout << "  GPU SDF Flex UI vs Baseline RGB diff: " << diffSdfVsBase
              << " | Pure SDF Glyphs+Widgets vs EmptyPanel diff: " << diffTextVsPanel << "\n";
    EXPECT_TRUE(diffSdfVsBase > 4.0 && diffTextVsPanel > 2.5,
                "Single-DrawCall SDF Chinese/English glyphs & Flex widgets visibly rendered");

    // 4c. Mid-flight dynamic glyph addition + zero-WaitIdle SDF atlas re-upload (same resolution)
    auto uiRoot2 = UiCanvas::MakePanel("gpu_card", FlexDirection::Column,
                                       {0.05f, 0.09f, 0.16f, 0.92f}, 20.0f, 16.0f, 10.0f);
    uiRoot2.style.anchor = FlexAnchor::Center;
    uiRoot2.style.minWidth = 480.0f;
    uiRoot2.AddChild(UiCanvas::MakeLabel("gpu_zh2", "矢量距离场抗锯齿渲染测试 2026", 28.0f,
                                         {0.42f, 0.98f, 0.78f, 1.0f}));
    uiRoot2.AddChild(UiCanvas::MakeProgressBar("gpu_prog", 0.30f, 14.0f,
                                               {0.98f, 0.56f, 0.24f, 1.0f}));
    uiRoot2.AddChild(UiCanvas::MakeButton("gpu_btn", "原型覆写同步完成  SYNC OK", 22.0f,
                                          {0.34f, 0.22f, 0.44f, 0.96f}));

    std::vector<renderer::passes::HudVertex> verts2;
    UiCanvas::EvaluateAndEmit(uiRoot2, font, static_cast<float>(kW), static_cast<float>(kH),
                              {16.0f, 16.0f, 16.0f, 16.0f}, {}, verts2);
    EXPECT_TRUE(font.IsDirty(), "SdfFontAtlas dirty after new dynamic Chinese glyphs added");
    sr.UpdateSdfFontAtlas(font.GetAtlasSize(), font.GetAtlasSize(), font.GetPixels());
    font.ClearDirty();
    sr.SetCustomOverlayVertices(verts2);

    ReadbackImage imgSdf2{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 2u, imgSdf2),
                "Rendered updated dynamic SDF glyphs with zero-WaitIdle pooled atlas re-upload");

    const double diffUpdate = MeanRgbDiff(imgSdf1, imgSdf2);
    std::cout << "  Dynamic SDF Atlas Update RGB diff: " << diffUpdate << " (threshold > 1.0)\n";
    EXPECT_TRUE(diffUpdate > 1.0, "Mid-flight dynamic SDF atlas re-upload updated rendered pixels");

    // 4d. Dynamic Resize (800x450) with Flex re-layout
    sr.OnResize(800u, 450u);
    std::vector<renderer::passes::HudVertex> vertsResized;
    UiCanvas::EvaluateAndEmit(uiRoot2, font, 800.0f, 450.0f, {16.0f, 16.0f, 16.0f, 16.0f}, {},
                              vertsResized);
    if (font.IsDirty()) {
        sr.UpdateSdfFontAtlas(font.GetAtlasSize(), font.GetAtlasSize(), font.GetPixels());
        font.ClearDirty();
    }
    sr.SetCustomOverlayVertices(vertsResized);

    ReadbackImage imgResized{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, 800u, 450u, frameIndex, 2u, imgResized),
                "Rendered Flex + SDF UI after dynamic OnResize(800x450)");

    sr.ShutdownResources();
    (void)device->WaitIdle();
}

}  // namespace

int main() {
    TestUtf8TrueTypeAndLruEviction();
    TestFlexLayoutAndSingleDrawCallBatch();
    TestPrefabHierarchyAndOverridePropagation();
    TestVulkanGpuSdfUiRendering();

    if (gFailures > 0) {
        std::cerr << "\n=== E12 (T-15 / ENG-C-14) FAILED with " << gFailures << " error(s) ===\n";
        return 1;
    }
    std::cout << "\n=== E12 (T-15 / ENG-C-14) SDF Chinese/Latin Font + Flex UI + Prefab Overrides PASSED ===\n";
    return 0;
}
