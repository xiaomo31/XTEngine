#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/assets/ktx2_loader.h"
#include "engine/renderer/generated/compiled_shaders.h"
#include "engine/renderer/passes/cinematic_post_pass.h"
#include "engine/renderer/passes/post_process_pass.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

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

bool CopyTextureToReadback(rhi::Device& device, rhi::Handle<rhi::Texture> tex, uint32_t width,
                           uint32_t height, rhi::ResourceState currentState,
                           ReadbackImage& outImg) {
    const size_t byteSize = static_cast<size_t>(width) * height * 4u;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = byteSize;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "M20ReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) return false;

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M20CopyCL";
    rhi::Handle<rhi::CommandList> clH{};
    if (!device.CreateCommandList(cld, clH).ok()) {
        (void)device.Destroy(rbBuf);
        return false;
    }

    rhi::CommandList* cl = device.GetCommandList(clH);
    rhi::ReadbackTicket tk{};
    bool ok = cl && cl->Begin().ok();
    if (ok && currentState != rhi::ResourceState::CopySrc) {
        rhi::BarrierDesc b{};
        b.texture = tex;
        b.range = {0, 1, 0, 1};
        b.before = currentState;
        b.after = rhi::ResourceState::CopySrc;
        cl->ResourceBarrier(b);
    }
    if (ok) {
        ok = device.GetReadbackManager()
                 ->Enqueue(*cl,
                           {rbBuf, tex, 0, 0, rhi::TextureAspect::All, {width, height, 1}, 0, 0},
                           &tk)
                 .ok() &&
             cl->End().ok();
    }
    if (ok) {
        rhi::SubmissionToken tok{};
        std::array<rhi::CommandList*, 1> sub{cl};
        ok = device.GetQueue(rhi::QueueType::Graphics)
                 ->Submit({sub, {}, "M20Readback"}, &tok)
                 .ok() &&
             device.GetReadbackManager()->Register(tok, tk).ok();
        if (ok) {
            std::vector<std::byte> raw(byteSize);
            ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
            (void)device.WaitForToken(tok, 5000000000ull);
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
    device.CollectGarbage();
    return ok;
}

bool RenderAndReadback(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t width,
                       uint32_t height, uint64_t& frameIndex, uint32_t warmupFrames,
                       ReadbackImage& outImg) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "M20TargetTex";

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
    if (!device.WaitForToken(lastTok, 5000000000ull).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    const bool ok =
        CopyTextureToReadback(device, tex, width, height, rhi::ResourceState::CopySrc, outImg);
    (void)device.Destroy(tex);
    device.CollectGarbage();
    return ok;
}

double MeanLuma(const ReadbackImage& img) {
    double sum = 0.0;
    const size_t n = static_cast<size_t>(img.width) * img.height;
    for (size_t i = 0; i < n; ++i) {
        sum += 0.2126 * img.rgba[i * 4 + 0] + 0.7152 * img.rgba[i * 4 + 1] +
               0.0722 * img.rgba[i * 4 + 2];
    }
    return n > 0 ? (sum / static_cast<double>(n)) : 0.0;
}

std::vector<uint8_t> BuildTestPatternRgba8(uint32_t w, uint32_t h) {
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4u, 255u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t off = (static_cast<size_t>(y) * w + x) * 4u;
            if (x < w / 2u && y < h / 2u) {
                // Top-left quadrant: solid emerald block (tests void-extent / solid encoding)
                out[off + 0] = 48u;
                out[off + 1] = 200u;
                out[off + 2] = 112u;
                out[off + 3] = 255u;
            } else if (x >= w / 2u && y < h / 2u) {
                // Top-right quadrant: smooth orange-to-blue gradient (tests interpolation weights)
                const float tx = static_cast<float>(x - w / 2u) / static_cast<float>(w / 2u - 1u);
                const float ty = static_cast<float>(y) / static_cast<float>(h / 2u - 1u);
                out[off + 0] = static_cast<uint8_t>(std::clamp(235.0f * (1.0f - tx) + 30.0f * tx, 0.0f, 255.0f));
                out[off + 1] = static_cast<uint8_t>(std::clamp(140.0f * (1.0f - ty) + 190.0f * ty, 0.0f, 255.0f));
                out[off + 2] = static_cast<uint8_t>(std::clamp(40.0f * (1.0f - tx) + 230.0f * tx, 0.0f, 255.0f));
                out[off + 3] = 255u;
            } else if (x < w / 2u && y >= h / 2u) {
                // Bottom-left quadrant: high-contrast warm marble stripes
                const bool stripe = (((x / 4u) + (y / 4u)) & 1u) != 0u;
                out[off + 0] = stripe ? 232u : 120u;
                out[off + 1] = stripe ? 196u : 88u;
                out[off + 2] = stripe ? 156u : 64u;
                out[off + 3] = 255u;
            } else {
                // Bottom-right quadrant: diagonal grayscale + cobalt ramp
                const float u = static_cast<float>(x - w / 2u) / static_cast<float>(w / 2u - 1u);
                const float v = static_cast<float>(y - h / 2u) / static_cast<float>(h / 2u - 1u);
                const float t = 0.5f * (u + v);
                out[off + 0] = static_cast<uint8_t>(40.0f + 180.0f * t);
                out[off + 1] = static_cast<uint8_t>(75.0f + 145.0f * t);
                out[off + 2] = static_cast<uint8_t>(160.0f + 85.0f * t);
                out[off + 3] = 255u;
            }
        }
    }
    return out;
}

std::vector<uint8_t> Downsample2xRgba8(const uint8_t* src, uint32_t sw, uint32_t sh) {
    const uint32_t dw = std::max<uint32_t>(1u, sw >> 1u);
    const uint32_t dh = std::max<uint32_t>(1u, sh >> 1u);
    std::vector<uint8_t> dst(static_cast<size_t>(dw) * dh * 4u, 255u);
    for (uint32_t y = 0; y < dh; ++y) {
        const uint32_t y0 = std::min(y * 2u, sh - 1u);
        const uint32_t y1 = std::min(y * 2u + 1u, sh - 1u);
        for (uint32_t x = 0; x < dw; ++x) {
            const uint32_t x0 = std::min(x * 2u, sw - 1u);
            const uint32_t x1 = std::min(x * 2u + 1u, sw - 1u);
            for (uint32_t c = 0; c < 4u; ++c) {
                const uint32_t s =
                    uint32_t(src[(size_t(y0) * sw + x0) * 4u + c]) +
                    uint32_t(src[(size_t(y0) * sw + x1) * 4u + c]) +
                    uint32_t(src[(size_t(y1) * sw + x0) * 4u + c]) +
                    uint32_t(src[(size_t(y1) * sw + x1) * 4u + c]);
                dst[(size_t(y) * dw + x) * 4u + c] = static_cast<uint8_t>((s + 2u) >> 2u);
            }
        }
    }
    return dst;
}

// 将压缩纹理通过硬件采样器直通渲染到 64x64 RGBA8 目标并回读，验证硬件解码准确度
bool SampleTextureOnGpu(rhi::Device& device, rhi::Handle<rhi::TextureView> srcView, uint32_t w,
                        uint32_t h, ReadbackImage& outImg) {
    renderer::passes::PostProcessPass post{};
    renderer::passes::CinematicPostPass cine{};
    std::unique_ptr<rhi::DescriptorCache> dcache;
    if (!post.Initialize(device).ok() || !cine.Initialize(device).ok() ||
        !rhi::CreateDescriptorCache(device, dcache).ok()) {
        cine.Shutdown();
        post.Shutdown();
        return false;
    }

    rhi::Handle<rhi::Shader> vs{};
    rhi::Handle<rhi::Shader> fs{};
    rhi::Handle<rhi::BindingLayout> bl{};
    rhi::Handle<rhi::PipelineLayout> pl{};
    rhi::Handle<rhi::Pipeline> pso{};
    rhi::Handle<rhi::Sampler> samp{};
    rhi::Handle<rhi::Texture> dstTex{};
    rhi::Handle<rhi::TextureView> dstView{};
    rhi::Handle<rhi::Buffer> gradingBuf{};
    rhi::Handle<rhi::CommandList> clH{};

    auto cleanup = [&]() {
        if (clH.IsValid()) (void)device.Destroy(clH);
        if (gradingBuf.IsValid()) (void)device.Destroy(gradingBuf);
        if (dstView.IsValid()) (void)device.Destroy(dstView);
        if (dstTex.IsValid()) (void)device.Destroy(dstTex);
        if (samp.IsValid()) (void)device.Destroy(samp);
        if (pso.IsValid()) (void)device.Destroy(pso);
        if (pl.IsValid()) (void)device.Destroy(pl);
        if (bl.IsValid()) (void)device.Destroy(bl);
        if (fs.IsValid()) (void)device.Destroy(fs);
        if (vs.IsValid()) (void)device.Destroy(vs);
        dcache->Shutdown();
        cine.Shutdown();
        post.Shutdown();
        device.CollectGarbage();
    };

    const auto lang = device.GetCaps().shaderLanguage;
    bool ok =
        device.CreateShader({rhi::ShaderStage::Vertex, lang,
                             renderer::compiled_shaders::SpvBytes(
                                 renderer::compiled_shaders::kPostTonemapVertSpv),
                             "main", "M20SampleVS"},
                            vs)
            .ok() &&
        device.CreateShader({rhi::ShaderStage::Fragment, lang,
                             renderer::compiled_shaders::SpvBytes(
                                 renderer::compiled_shaders::kPostTonemapFragSpv),
                             "main", "M20SampleFS"},
                            fs)
            .ok();

    std::array<rhi::BindingLayoutItem, 6> blItems{{
        {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {1, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {3, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {5, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Fragment, false, {}},
    }};
    if (ok) ok = device.CreateBindingLayout({blItems, "M20SampleBL"}, bl).ok();
    std::array<rhi::Handle<rhi::BindingLayout>, 1> setLayouts{bl};
    if (ok) ok = device.CreatePipelineLayout({setLayouts, 16, "M20SamplePL"}, pl).ok();

    std::array<rhi::Format, 1> rtFmts{rhi::Format::RGBA8Unorm};
    rhi::PipelineDesc pd{};
    pd.type = rhi::PipelineType::Graphics;
    pd.vertexShader = vs;
    pd.fragmentShader = fs;
    pd.layout = pl;
    pd.rasterizer.cullMode = rhi::CullMode::None;
    pd.renderTargetFormats = rtFmts;
    pd.debugName = "M20SamplePSO";
    if (ok) ok = device.CreatePipeline(pd, pso).ok();

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.debugName = "M20SampleNearest";
    if (ok) ok = device.CreateSampler(sd, samp).ok();

    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {w, h, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "M20DecodeOutTex";
    if (ok) ok = device.CreateTexture(td, dstTex).ok();
    if (ok) {
        rhi::TextureViewDesc tvd{};
        tvd.texture = dstTex;
        tvd.viewType = rhi::TextureViewType::Texture2D;
        tvd.format = rhi::Format::RGBA8Unorm;
        ok = device.CreateTextureView(tvd, dstView).ok();
    }

    rhi::BufferDesc gb{};
    gb.size = 48;
    gb.usage = rhi::BufferUsage::Uniform;
    gb.memory = rhi::MemoryType::Upload;
    gb.debugName = "M20GradingUbo";
    if (ok) ok = device.CreateBuffer(gb, gradingBuf).ok();
    if (ok) {
        void* p = nullptr;
        if (device.MapBuffer(gradingBuf, &p).ok() && p) {
            std::memset(p, 0, 48);
            device.UnmapBuffer(gradingBuf);
        }
    }

    if (ok) {
        rhi::CommandListDesc cld{};
        cld.queueType = rhi::QueueType::Graphics;
        cld.debugName = "M20SampleCL";
        ok = device.CreateCommandList(cld, clH).ok();
    }

    if (ok) {
        rhi::CommandList* cl = device.GetCommandList(clH);
        ok = cl && cl->Begin().ok();
        if (ok) {
            // Upload PostProcess / Cinematic fallback textures & buffers first
            std::vector<rhi::BarrierDesc> preUp;
            auto addPre = [&](rhi::Handle<rhi::Texture> t) {
                if (!t.IsValid()) return;
                rhi::BarrierDesc b{};
                b.texture = t;
                b.range = {0, 1, 0, 1};
                b.before = rhi::ResourceState::Undefined;
                b.after = rhi::ResourceState::CopyDst;
                preUp.push_back(b);
            };
            addPre(post.GetFallbackBlackTexture());
            for (uint32_t i = 0; i < 4u; ++i) {
                addPre(cine.GetLutTexture(static_cast<renderer::passes::ColorGradingPreset>(i)));
            }
            if (!preUp.empty()) cl->ResourceBarriers(preUp);
            ok = device.GetUploadManager()->Flush(*cl).ok();
            std::vector<rhi::BarrierDesc> postUp;
            for (const auto& b0 : preUp) {
                rhi::BarrierDesc b = b0;
                b.before = rhi::ResourceState::CopyDst;
                b.after = rhi::ResourceState::ShaderRead;
                postUp.push_back(b);
            }
            {
                rhi::BarrierDesc b{};
                b.buffer = post.GetFallbackExposureBuffer();
                b.before = rhi::ResourceState::CopyDst;
                b.after = rhi::ResourceState::StorageRead;
                postUp.push_back(b);
            }
            {
                rhi::BarrierDesc b{};
                b.texture = dstTex;
                b.range = {0, 1, 0, 1};
                b.before = rhi::ResourceState::Undefined;
                b.after = rhi::ResourceState::RenderTarget;
                postUp.push_back(b);
            }
            cl->ResourceBarriers(postUp);

            std::array<rhi::BindingItem, 6> items{};
            items[0].binding = 0;
            items[0].textureView = srcView;
            items[1].binding = 1;
            items[1].sampler = samp;
            items[2].binding = 2;
            items[2].textureView = post.GetFallbackBlackView();
            items[3].binding = 3;
            items[3].buffer = post.GetFallbackExposureBuffer();
            items[4].binding = 4;
            items[4].textureView = cine.GetLutView(renderer::passes::ColorGradingPreset::Neutral);
            items[5].binding = 5;
            items[5].buffer = gradingBuf;

            rhi::Handle<rhi::BindingSet> set{};
            if (ok) ok = dcache->AcquireOrUpdateSet({bl, items, "M20SampleSet"}, 0, set).ok();
            if (ok) {
                rhi::RenderPassAttachment att{};
                att.view = dstView;
                att.loadOp = rhi::LoadOp::Clear;
                att.storeOp = rhi::StoreOp::Store;
                att.clear.kind = rhi::ClearValue::Kind::Color;
                att.clear.color = {0.0f, 0.0f, 0.0f, 1.0f};
                std::array<rhi::RenderPassAttachment, 1> atts{att};
                rhi::RenderPassDesc rp{};
                rp.colorAttachments = atts;
                rp.renderArea = {0, 0, w, h};
                rp.debugName = "M20SamplePass";
                cl->BeginRenderPass(rp);
                cl->SetPipeline(pso);
                cl->SetViewport({0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f});
                cl->SetScissor({0, 0, w, h});
                cl->SetBindingSet(0, set);
                const float pc[4] = {-1.0f, 0.0f, 0.0f, 0.0f};  // diagnostic direct passthrough
                cl->SetPushConstants(0, std::as_bytes(std::span(pc)));
                cl->Draw(3, 1, 0, 0);
                cl->EndRenderPass();

                rhi::BarrierDesc b1{};
                b1.texture = dstTex;
                b1.range = {0, 1, 0, 1};
                b1.before = rhi::ResourceState::RenderTarget;
                b1.after = rhi::ResourceState::CopySrc;
                cl->ResourceBarrier(b1);
                ok = cl->End().ok();
            }
        }
        if (ok) {
            rhi::SubmissionToken tok{};
            std::array<rhi::CommandList*, 1> sub{cl};
            ok = device.GetQueue(rhi::QueueType::Graphics)
                     ->Submit({sub, {}, "M20SampleSubmit"}, &tok)
                     .ok() &&
                 device.WaitForToken(tok, 5000000000ull).ok();
        }
    }

    if (ok) {
        ok = CopyTextureToReadback(device, dstTex, w, h, rhi::ResourceState::CopySrc, outImg);
    }

    cleanup();
    return ok;
}

void TestM20Ktx2AndHardwareBlockDecode(rhi::Device& device) {
    std::cout << "[M20-1] Testing KTX2 v2 round-trip + real GPU ASTC/BC7 hardware decode...\n";
    constexpr uint32_t kW = 64;
    constexpr uint32_t kH = 64;

    // Build full 7-level mip chain (64, 32, 16, 8, 4, 2, 1)
    std::vector<std::pair<rhi::Extent2D, std::vector<uint8_t>>> rgbaMips;
    rgbaMips.push_back({{kW, kH}, BuildTestPatternRgba8(kW, kH)});
    uint32_t mw = kW, mh = kH;
    while (mw > 1u || mh > 1u) {
        auto next = Downsample2xRgba8(rgbaMips.back().second.data(), mw, mh);
        mw = std::max<uint32_t>(1u, mw >> 1u);
        mh = std::max<uint32_t>(1u, mh >> 1u);
        rgbaMips.push_back({{mw, mh}, std::move(next)});
    }

    const std::array<rhi::Format, 6> candidates = {
        rhi::Format::ASTC4x4Unorm,     rhi::Format::ASTC4x4UnormSrgb,
        rhi::Format::ASTC6x6Unorm,     rhi::Format::ASTC8x8Unorm,
        rhi::Format::BC7Unorm,         rhi::Format::BC7UnormSrgb,
    };

    uint32_t hardwareTestedCount = 0;
    for (rhi::Format fmt : candidates) {
        const auto fi = rhi::GetStaticFormatInfo(fmt);
        EXPECT_TRUE(fi.compressed && fi.bytesPerBlock == 16u,
                    "Compressed format metadata must report 16 bytes/block");

        // 1. CPU KTX2 v2 encode + parse round-trip (always tested regardless of hardware)
        std::vector<uint8_t> ktx2Bytes;
        EXPECT_OK(renderer::assets::EncodeKtx2FromRgba8Mips(rgbaMips, fmt, ktx2Bytes),
                  "EncodeKtx2FromRgba8Mips");

        renderer::assets::LoadedKtx2Texture parsed{};
        EXPECT_OK(renderer::assets::LoadKtx2FromMemory(ktx2Bytes, parsed),
                  "LoadKtx2FromMemory");
        EXPECT_TRUE(parsed.width == kW && parsed.height == kH, "KTX2 dimensions mismatch");
        EXPECT_TRUE(parsed.format == fmt, "KTX2 format round-trip mismatch");
        EXPECT_TRUE(parsed.mipLevels.size() == rgbaMips.size(), "KTX2 mip count mismatch");

        // 2. If GPU hardware supports this format, upload full mip chain and decode via GPU sampler
        const auto sup = device.QueryFormatSupport(fmt);
        if (!rhi::Has(sup, rhi::FormatSupport::Sampled)) {
            continue;
        }
        ++hardwareTestedCount;

        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = fmt;
        td.extent = {kW, kH, 1};
        td.mipLevels = static_cast<uint32_t>(parsed.mipLevels.size());
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        td.debugName = "M20CompressedTestTex";

        rhi::Handle<rhi::Texture> tex{};
        EXPECT_OK(device.CreateTexture(td, tex), "CreateTexture for compressed format");

        rhi::TextureViewDesc tvd{};
        tvd.texture = tex;
        tvd.viewType = rhi::TextureViewType::Texture2D;
        tvd.format = fmt;
        tvd.baseMip = 0;
        tvd.mipCount = td.mipLevels;
        rhi::Handle<rhi::TextureView> view{};
        EXPECT_OK(device.CreateTextureView(tvd, view), "CreateTextureView for compressed format");

        for (uint32_t m = 0; m < td.mipLevels; ++m) {
            rhi::UploadTextureDesc utd{};
            utd.texture = tex;
            utd.mip = m;
            utd.extent = {parsed.mipLevels[m].width, parsed.mipLevels[m].height, 1};
            utd.data = parsed.mipLevels[m].data.data();
            utd.dataSize = parsed.mipLevels[m].data.size();
            EXPECT_OK(device.GetUploadManager()->UploadTexture(utd),
                      "UploadTexture for compressed mip");
        }

        // Flush upload and transition all mips to ShaderRead
        rhi::Handle<rhi::CommandList> upClH{};
        rhi::CommandListDesc upCld{};
        upCld.queueType = rhi::QueueType::Graphics;
        upCld.debugName = "M20UpCL";
        EXPECT_OK(device.CreateCommandList(upCld, upClH), "Create upload CL");
        rhi::CommandList* upCl = device.GetCommandList(upClH);
        EXPECT_OK(upCl->Begin(), "Begin upload CL");
        {
            rhi::BarrierDesc b{};
            b.texture = tex;
            b.range = {0, td.mipLevels, 0, 1};
            b.before = rhi::ResourceState::Undefined;
            b.after = rhi::ResourceState::CopyDst;
            upCl->ResourceBarrier(b);
            EXPECT_OK(device.GetUploadManager()->Flush(*upCl), "Flush compressed upload");
            b.before = rhi::ResourceState::CopyDst;
            b.after = rhi::ResourceState::ShaderRead;
            upCl->ResourceBarrier(b);
            EXPECT_OK(upCl->End(), "End upload CL");
        }
        rhi::SubmissionToken upTok{};
        std::array<rhi::CommandList*, 1> sub{upCl};
        EXPECT_OK(device.GetQueue(rhi::QueueType::Graphics)->Submit({sub, {}, "M20Up"}, &upTok),
                  "Submit compressed upload");
        EXPECT_OK(device.WaitForToken(upTok, 5000000000ull), "Wait compressed upload");
        (void)device.Destroy(upClH);

        ReadbackImage decoded{};
        EXPECT_TRUE(SampleTextureOnGpu(device, view, kW, kH, decoded),
                    "SampleTextureOnGpu for compressed texture");

        // Compare decoded pixels against expected RGBA8 (accounting for sRGB->Linear on sRGB formats)
        double mae = 0.0;
        uint32_t errorMagentaPixels = 0;
        const auto srgbToLin = [](uint8_t s) -> double {
            const double x = static_cast<double>(s) / 255.0;
            const double lin =
                (x <= 0.04045) ? (x / 12.92) : std::pow((x + 0.055) / 1.055, 2.4);
            return lin * 255.0;
        };
        const auto& mip0Rgba = rgbaMips[0].second;
        for (size_t i = 0; i < static_cast<size_t>(kW) * kH; ++i) {
            const uint8_t dr = decoded.rgba[i * 4 + 0];
            const uint8_t dg = decoded.rgba[i * 4 + 1];
            const uint8_t db = decoded.rgba[i * 4 + 2];
            if (dr > 240u && dg < 15u && db > 240u) {
                ++errorMagentaPixels;
            }
            const double er = fi.srgb ? srgbToLin(mip0Rgba[i * 4 + 0]) : mip0Rgba[i * 4 + 0];
            const double eg = fi.srgb ? srgbToLin(mip0Rgba[i * 4 + 1]) : mip0Rgba[i * 4 + 1];
            const double eb = fi.srgb ? srgbToLin(mip0Rgba[i * 4 + 2]) : mip0Rgba[i * 4 + 2];
            mae += (std::abs(double(dr) - er) + std::abs(double(dg) - eg) +
                    std::abs(double(db) - eb)) /
                   3.0;
        }
        mae /= static_cast<double>(kW * kH);

        const char* fmtName = renderer::assets::FormatShortName(fmt);
        std::cout << "  - Hardware decoded " << fmtName << " (" << td.mipLevels
                  << " mips, raw=" << (kW * kH * 4u)
                  << "B -> mip0=" << parsed.mipLevels[0].data.size() << "B): MAE=" << mae
                  << ", errorMagenta=" << errorMagentaPixels << "\n";

        EXPECT_TRUE(errorMagentaPixels == 0u,
                    std::string(fmtName) + " decoded ASTC error-magenta blocks!");
        const double maxAllowedMae = (fi.blockExtent.width >= 8u) ? 28.0 : 18.0;
        EXPECT_TRUE(mae < maxAllowedMae,
                    std::string(fmtName) + " hardware decode MAE too high");

        (void)device.Destroy(view);
        (void)device.Destroy(tex);
        device.CollectGarbage();
    }

    EXPECT_TRUE(hardwareTestedCount > 0u,
                "GPU must support at least one hardware compressed texture format (ASTC or BC7)");
}

void TestM20SceneRendererCompressedPbr(rhi::Device& device) {
    std::cout << "[M20-2] Testing SceneRenderer Bindless compressed PBR textures + VRAM savings...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;

    // Reference uncompressed RGBA8 render
    renderer::SceneRendererConfig rawCfg{};
    rawCfg.instanceCount = 32;
    rawCfg.enableBindlessMaterials = true;
    rawCfg.enableSrgbTextures = true;
    rawCfg.enableMipmaps = true;
    rawCfg.enableCompressedTextures = false;
    rawCfg.enableHudOverlay = false;
    renderer::SceneRenderer rawSr(device, {}, rawCfg);
    EXPECT_OK(rawSr.Initialize(rhi::Format::RGBA8Unorm), "Init raw RGBA8 SceneRenderer");
    ReadbackImage rawImg{};
    EXPECT_TRUE(RenderAndReadback(device, rawSr, kW, kH, frameIdx, 2, rawImg), "Render raw RGBA8");
    const auto rawSt = rawSr.GetLastFrameStats();
    rawSr.ShutdownResources();

    // Compressed Auto (ASTC4x4 on Adreno / ASTC4x4 or BC7 on Lavapipe)
    renderer::SceneRendererConfig compCfg = rawCfg;
    compCfg.enableCompressedTextures = true;
    compCfg.compressedTextureMode = renderer::assets::CompressedTextureMode::Auto;
    renderer::SceneRenderer compSr(device, {}, compCfg);
    EXPECT_OK(compSr.Initialize(rhi::Format::RGBA8Unorm), "Init compressed SceneRenderer");
    ReadbackImage compImg{};
    EXPECT_TRUE(RenderAndReadback(device, compSr, kW, kH, frameIdx, 2, compImg),
                "Render compressed PBR");
    const auto compSt = compSr.GetLastFrameStats();
    compSr.ShutdownResources();

    const double rawLuma = MeanLuma(rawImg);
    const double compLuma = MeanLuma(compImg);
    std::cout << "  - Raw VRAM=" << rawSt.textureGpuBytes << "B (luma=" << rawLuma
              << ") vs Compressed "
              << renderer::assets::FormatShortName(compSt.activeCompressedTextureFormat)
              << " VRAM=" << compSt.textureGpuBytes << "B (ratio=" << compSt.textureCompressionRatio
              << "x, luma=" << compLuma << ")\n";

    EXPECT_TRUE(compSt.compressedTexturesActive, "Compressed PBR textures must activate");
    EXPECT_TRUE(compSt.textureCompressionRatio >= 3.5f,
                "Expected >= 3.5x VRAM reduction with ASTC4x4/BC7");
    EXPECT_TRUE(compSt.textureGpuBytes < rawSt.textureGpuBytes,
                "Compressed VRAM bytes must be strictly smaller than RGBA8");
    EXPECT_TRUE(std::abs(compLuma - rawLuma) < 12.0,
                "Compressed PBR render must closely match uncompressed RGBA8 luminance");

    // Verify ASTC8x8 (~14x compression) when ASTC 8x8 is supported
    if (rhi::Has(device.QueryFormatSupport(rhi::Format::ASTC8x8Unorm),
                 rhi::FormatSupport::Sampled)) {
        renderer::SceneRendererConfig astc8Cfg = compCfg;
        astc8Cfg.compressedTextureMode = renderer::assets::CompressedTextureMode::Astc8x8;
        renderer::SceneRenderer astc8Sr(device, {}, astc8Cfg);
        EXPECT_OK(astc8Sr.Initialize(rhi::Format::RGBA8Unorm), "Init ASTC8x8 SceneRenderer");
        ReadbackImage astc8Img{};
        EXPECT_TRUE(RenderAndReadback(device, astc8Sr, kW, kH, frameIdx, 2, astc8Img),
                    "Render ASTC8x8 PBR");
        const auto st8 = astc8Sr.GetLastFrameStats();
        astc8Sr.ShutdownResources();
        std::cout << "  - ASTC8x8 VRAM=" << st8.textureGpuBytes
                  << "B (ratio=" << st8.textureCompressionRatio << "x)\n";
        EXPECT_TRUE(st8.textureCompressionRatio >= 10.0f,
                    "ASTC 8x8 should achieve >= 10x VRAM compression ratio");
    }
}

void TestM20GpuDrivenLodAndDebugView(rhi::Device& device) {
    std::cout << "[M20-3] Testing GPU-driven 3-level LOD culling, bias response & LOD debug view...\n";
    constexpr uint32_t kW = 320;
    constexpr uint32_t kH = 180;
    uint64_t frameIdx = 0;

    renderer::SceneRendererConfig cfg{};
    cfg.enableStressScene = true;
    cfg.instanceCount = 10000;
    cfg.enableLod = true;
    cfg.lodBias = 1.0f;
    cfg.enableHiZOcclusionCulling = true;
    cfg.enableTwoPhaseHiZ = true;
    cfg.enableGpuStatsReadback = true;
    cfg.enableBindlessMaterials = true;
    cfg.enableCompressedTextures = true;
    cfg.enableHudOverlay = false;

    renderer::SceneRenderer sr(device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Init LOD SceneRenderer");

    ReadbackImage img{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 5, img), "Render LOD warmup");
    const auto stDefault = sr.GetLastFrameStats();

    std::cout << "  - Default LOD (bias=1.0): visible=" << stDefault.gpuVisibleInstances
              << " -> LOD0=" << stDefault.gpuLod0Count << ", LOD1=" << stDefault.gpuLod1Count
              << ", LOD2=" << stDefault.gpuLod2Count << "\n";

    EXPECT_TRUE(stDefault.lodActive, "3-level GPU LOD must be active");
    EXPECT_TRUE(stDefault.gpuStatsValid, "GPU cull stats readback must become valid");
    EXPECT_TRUE(stDefault.gpuLod0Count > 0u, "Must have LOD0 high-detail foreground instances");
    EXPECT_TRUE(stDefault.gpuLod1Count > 0u, "Must have LOD1 mid-detail instances");
    EXPECT_TRUE(stDefault.gpuLod2Count > 0u, "Must have LOD2 low-detail distant instances");
    EXPECT_TRUE(stDefault.gpuLod0Count + stDefault.gpuLod1Count + stDefault.gpuLod2Count ==
                    stDefault.gpuVisibleInstances,
                "LOD0 + LOD1 + LOD2 must equal gpuVisibleInstances");

    // Live zero-rebuild LOD Bias shift: increase bias -> more LOD0, fewer LOD2
    sr.SetLodBias(2.4f);
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 4, img), "Render LOD bias=2.4");
    const auto stHighBias = sr.GetLastFrameStats();

    sr.SetLodBias(0.35f);
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 4, img), "Render LOD bias=0.35");
    const auto stLowBias = sr.GetLastFrameStats();

    std::cout << "  - High bias (2.4x): LOD0=" << stHighBias.gpuLod0Count
              << ", LOD2=" << stHighBias.gpuLod2Count
              << " | Low bias (0.35x): LOD0=" << stLowBias.gpuLod0Count
              << ", LOD2=" << stLowBias.gpuLod2Count << "\n";
    EXPECT_TRUE(stHighBias.gpuLod0Count > stLowBias.gpuLod0Count,
                "Higher LOD bias must increase LOD0 count");
    EXPECT_TRUE(stLowBias.gpuLod2Count > stHighBias.gpuLod2Count,
                "Lower LOD bias must shift distant instances to LOD2");

    // Switch to DebugViewMode::LodLevel and verify Green (LOD0), Yellow (LOD1), Blue (LOD2) pixels
    sr.SetLodBias(1.0f);
    sr.SetDebugViewMode(renderer::DebugViewMode::LodLevel);
    ReadbackImage lodImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 3, lodImg), "Render LOD debug view");

    uint32_t greenPx = 0, yellowPx = 0, bluePx = 0;
    const size_t totalPx = static_cast<size_t>(kW) * kH;
    for (size_t i = 0; i < totalPx; ++i) {
        const uint8_t r = lodImg.rgba[i * 4 + 0];
        const uint8_t g = lodImg.rgba[i * 4 + 1];
        const uint8_t b = lodImg.rgba[i * 4 + 2];
        if (g > 90u && g > r + 40u && g > b + 30u) {
            ++greenPx;
        } else if (r > 95u && g > 75u && b < 55u) {
            ++yellowPx;
        } else if (b > 95u && b > r + 40u && b > g + 20u) {
            ++bluePx;
        }
    }
    std::cout << "  - LOD Debug View pixels: LOD0(Green)=" << greenPx
              << ", LOD1(Yellow)=" << yellowPx << ", LOD2(Blue)=" << bluePx << "\n";
    EXPECT_TRUE(greenPx > 200u, "LOD debug view must show Green LOD0 foreground pixels");
    EXPECT_TRUE(yellowPx > 200u, "LOD debug view must show Yellow LOD1 midground pixels");
    EXPECT_TRUE(bluePx > 200u, "LOD debug view must show Blue LOD2 horizon pixels");

    sr.ShutdownResources();
}

void TestM20Stress10kTwoPhaseHiZAndResize(rhi::Device& device) {
    std::cout << "[M20-4] Testing 10,000-instance stress scene + Two-Phase Hi-Z + CSM + Resize...\n";
    uint64_t frameIdx = 0;

    renderer::SceneRendererConfig cfg{};
    cfg.enableStressScene = true;
    cfg.instanceCount = 10000;
    cfg.enableLod = true;
    cfg.enableCompressedTextures = true;
    cfg.enableSrgbTextures = true;
    cfg.enableMipmaps = true;
    cfg.enableBindlessMaterials = true;
    cfg.enableHiZOcclusionCulling = true;
    cfg.enableTwoPhaseHiZ = true;
    cfg.enableGpuStatsReadback = true;
    cfg.enableCsmShadows = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableHudOverlay = true;

    renderer::SceneRenderer sr(device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Init 10K stress SceneRenderer");

    ReadbackImage img1{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 320, 180, frameIdx, 5, img1),
                "Render 10K stress scene @ 320x180");
    const auto st1 = sr.GetLastFrameStats();

    std::cout << "  - 10K Stress @320x180: total=" << st1.totalInstances
              << ", gpuVis=" << st1.gpuVisibleInstances
              << ", frustumCulled=" << st1.gpuFrustumCulled
              << ", hizCulled=" << st1.gpuHiZCulled
              << ", LOD=" << st1.gpuLod0Count << "/" << st1.gpuLod1Count << "/" << st1.gpuLod2Count
              << ", CSM=" << (st1.csmShadowsActive ? "ON" : "OFF")
              << ", CTEX=" << st1.textureCompressionRatio << "x\n";

    EXPECT_TRUE(st1.totalInstances == 10000u, "Stress scene must have 10,000 instances");
    EXPECT_TRUE(st1.hizOcclusionActive, "Hi-Z occlusion culling must be active");
    EXPECT_TRUE(st1.gpuStatsValid, "GPU stats must be valid in 10K stress scene");
    EXPECT_TRUE(st1.gpuVisibleInstances > 0u && st1.gpuVisibleInstances < 10000u,
                "GPU culling must cull out-of-frustum / occluded instances");
    EXPECT_TRUE(st1.gpuFrustumCulled > 1000u, "Frustum culling must cull >1000 instances");
    EXPECT_TRUE(st1.gpuHiZCulled > 0u,
                "Hi-Z occlusion culling behind front colonnade must cull >0 instances");
    EXPECT_TRUE(st1.csmShadowsActive, "3-Cascade CSM shadows must be active in 10K stress scene");
    EXPECT_TRUE(st1.compressedTexturesActive, "Hardware compressed textures must be active");
    EXPECT_TRUE(MeanLuma(img1) > 12.0, "10K stress scene image must be non-blank");

    // Dynamic camera pan + OnResize
    renderer::scene::CameraInputState camIn{};
    camIn.moveForward = 0.6f;
    camIn.moveRight = 0.3f;
    sr.UpdateCamera(camIn, 0.2f);
    sr.OnResize(400, 225);

    ReadbackImage img2{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 400, 225, frameIdx, 3, img2),
                "Render 10K stress scene after OnResize @ 400x225");
    EXPECT_TRUE(MeanLuma(img2) > 12.0, "Post-resize 10K stress scene must remain valid");

    sr.ShutdownResources();
}

}  // namespace

int main() {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Vulkan;
    desc.enableDebugLayer = true;
    desc.framesInFlight = 2;
    desc.appName = "test_m20_ktx2_lod_stress";
    const std::array<rhi::QueueType, 2> queues{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    desc.requestedQueues = queues;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(desc, device);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        desc.requestedQueues = {};
        r = rhi::CreateDevice(desc, device);
    }
    if (!r.ok() || !device) {
        std::cout << "[SKIP] Vulkan device unavailable (" << r.message << ")\n";
        return 0;
    }

    const auto& caps = device->GetCaps();
    std::cout << "[M20] Running on GPU: " << device->GetAdapterInfo().name
              << " (bindless=" << (caps.bindless ? "on" : "off")
              << ", indirectCount=" << (caps.multiDrawIndirectCount ? "on" : "off")
              << ", ASTC4x4="
              << (rhi::Has(device->QueryFormatSupport(rhi::Format::ASTC4x4Unorm),
                           rhi::FormatSupport::Sampled)
                      ? "on"
                      : "off")
              << ", BC7="
              << (rhi::Has(device->QueryFormatSupport(rhi::Format::BC7Unorm),
                           rhi::FormatSupport::Sampled)
                      ? "on"
                      : "off")
              << ")\n";

    TestM20Ktx2AndHardwareBlockDecode(*device);
    TestM20SceneRendererCompressedPbr(*device);
    TestM20GpuDrivenLodAndDebugView(*device);
    TestM20Stress10kTwoPhaseHiZAndResize(*device);

    (void)device->Shutdown();

    if (gFailures == 0) {
        std::cout << "=== ALL M20 KTX2/ASTC/BC7 + 3-LEVEL GPU LOD + 10K STRESS TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== M20 TESTS FAILED WITH " << gFailures << " ERRORS ===\n";
    return 1;
}
