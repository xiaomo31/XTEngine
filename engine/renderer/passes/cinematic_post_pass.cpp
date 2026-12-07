#include "engine/renderer/passes/cinematic_post_pass.h"

#include <algorithm>
#include <cmath>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

namespace {

inline uint8_t FloatToUnorm8(float v) noexcept {
    const float c = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(c * 255.0f));
}

}  // namespace

CinematicPostPass::~CinematicPostPass() { Shutdown(); }

void CinematicPostPass::BuildPresetLutData(
    ColorGradingPreset preset,
    std::array<uint8_t, kLutDim * kLutDim * kLutDim * 4>& out) const {
    const float invMax = 1.0f / static_cast<float>(kLutDim - 1u);
    for (uint32_t bz = 0; bz < kLutDim; ++bz) {
        const float b = static_cast<float>(bz) * invMax;
        for (uint32_t gy = 0; gy < kLutDim; ++gy) {
            const float g = static_cast<float>(gy) * invMax;
            for (uint32_t rx = 0; rx < kLutDim; ++rx) {
                const float r = static_cast<float>(rx) * invMax;
                float oR = r;
                float oG = g;
                float oB = b;

                const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;

                switch (preset) {
                    case ColorGradingPreset::Neutral:
                        break;

                    case ColorGradingPreset::FilmicWarm: {
                        // Golden-hour cinema grade: warm amber highlights + softly lifted warm shadows
                        const float sCurveR = r * r * (3.0f - 2.0f * r);
                        const float sCurveG = g * g * (3.0f - 2.0f * g);
                        const float sCurveB = b * b * (3.0f - 2.0f * b);
                        oR = std::clamp(0.75f * r + 0.25f * sCurveR, 0.0f, 1.0f);
                        oG = std::clamp(0.78f * g + 0.22f * sCurveG, 0.0f, 1.0f);
                        oB = std::clamp(0.82f * b + 0.18f * sCurveB, 0.0f, 1.0f);
                        const float hiWeight = std::clamp((luma - 0.35f) / 0.65f, 0.0f, 1.0f);
                        oR = std::clamp(oR * (1.06f + 0.08f * hiWeight) + 0.015f, 0.0f, 1.0f);
                        oG = std::clamp(oG * (1.00f + 0.02f * hiWeight) + 0.008f, 0.0f, 1.0f);
                        oB = std::clamp(oB * (0.86f - 0.08f * hiWeight), 0.0f, 1.0f);
                        break;
                    }

                    case ColorGradingPreset::CyberTealOrange: {
                        // Split-tone blockbuster grade: cool cyan-teal shadows, warm orange highlights
                        const float sh = std::clamp(1.0f - luma * 1.45f, 0.0f, 1.0f);
                        const float hi = std::clamp((luma - 0.30f) * 1.45f, 0.0f, 1.0f);
                        oR = r * (1.0f - 0.22f * sh + 0.18f * hi) + 0.03f * hi;
                        oG = g * (1.0f + 0.05f * sh + 0.03f * hi) + 0.01f * sh;
                        oB = b * (1.0f + 0.24f * sh - 0.20f * hi) + 0.04f * sh;
                        // Gentle S-curve contrast boost
                        oR = std::clamp((oR - 0.5f) * 1.12f + 0.5f, 0.0f, 1.0f);
                        oG = std::clamp((oG - 0.5f) * 1.10f + 0.5f, 0.0f, 1.0f);
                        oB = std::clamp((oB - 0.5f) * 1.12f + 0.5f, 0.0f, 1.0f);
                        break;
                    }

                    case ColorGradingPreset::NoirMonochrome: {
                        // High-contrast silver-gelatin monochrome with subtle cool shadow sheen
                        float mono = std::clamp((luma - 0.5f) * 1.32f + 0.5f, 0.0f, 1.0f);
                        mono = mono * mono * (3.0f - 2.0f * mono) * 0.45f + mono * 0.55f;
                        const float sh = 1.0f - mono;
                        oR = std::clamp(mono * (0.992f - 0.012f * sh), 0.0f, 1.0f);
                        oG = std::clamp(mono * 0.998f, 0.0f, 1.0f);
                        oB = std::clamp(mono * (1.006f + 0.015f * sh), 0.0f, 1.0f);
                        break;
                    }

                    case ColorGradingPreset::Count:
                        break;
                }

                const size_t idx =
                    ((static_cast<size_t>(bz) * kLutDim + gy) * kLutDim + rx) * 4u;
                out[idx + 0] = FloatToUnorm8(oR);
                out[idx + 1] = FloatToUnorm8(oG);
                out[idx + 2] = FloatToUnorm8(oB);
                out[idx + 3] = 255u;
            }
        }
    }
}

rhi::Result CinematicPostPass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();

    rhi::SamplerDesc pSd{};
    pSd.minFilter = rhi::Filter::Nearest;
    pSd.magFilter = rhi::Filter::Nearest;
    pSd.mipFilter = rhi::Filter::Nearest;
    pSd.addressU = rhi::AddressMode::ClampToEdge;
    pSd.addressV = rhi::AddressMode::ClampToEdge;
    pSd.addressW = rhi::AddressMode::ClampToEdge;
    pSd.debugName = "CinematicPointClampSampler";
    rhi::Result r = device.CreateSampler(pSd, pointClampSampler_);
    if (!r.ok()) { Shutdown(); return r; }

    rhi::SamplerDesc lSd{};
    lSd.minFilter = rhi::Filter::Linear;
    lSd.magFilter = rhi::Filter::Linear;
    lSd.mipFilter = rhi::Filter::Linear;
    lSd.addressU = rhi::AddressMode::ClampToEdge;
    lSd.addressV = rhi::AddressMode::ClampToEdge;
    lSd.addressW = rhi::AddressMode::ClampToEdge;
    lSd.debugName = "CinematicLinearClampSampler";
    r = device.CreateSampler(lSd, linearClampSampler_);
    if (!r.ok()) { Shutdown(); return r; }

    // 1. 构建 4 套 16x16x16 3D Color Grading LUT 纹理并排队上传
    if (caps.maxTexture3DDimension >= kLutDim) {
        std::array<uint8_t, kLutDim * kLutDim * kLutDim * 4> lutBytes{};
        for (uint32_t i = 0; i < kLutCount; ++i) {
            const auto preset = static_cast<ColorGradingPreset>(i);
            BuildPresetLutData(preset, lutBytes);

            rhi::TextureDesc ltd{};
            ltd.type = rhi::TextureType::Texture3D;
            ltd.format = rhi::Format::RGBA8Unorm;
            ltd.extent = {kLutDim, kLutDim, kLutDim};
            ltd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
            ltd.debugName = "ColorGradingLut3D";
            r = device.CreateTexture(ltd, lutTextures_[i]);
            if (!r.ok()) { Shutdown(); return r; }

            r = device.CreateTextureView(
                {lutTextures_[i], rhi::TextureViewType::Texture3D, rhi::Format::RGBA8Unorm},
                lutViews_[i]);
            if (!r.ok()) { Shutdown(); return r; }

            rhi::UploadTextureDesc utd{};
            utd.texture = lutTextures_[i];
            utd.extent = {kLutDim, kLutDim, kLutDim};
            utd.data = lutBytes.data();
            utd.dataSize = lutBytes.size();
            r = device.GetUploadManager()->UploadTexture(utd);
            if (!r.ok()) { Shutdown(); return r; }
        }
        lutSupported_ = true;
    }

    if (!caps.computeShader) {
        return rhi::Result::Success();
    }

    const rhi::ShaderLanguage lang = caps.shaderLanguage;
    const bool rgba16Ok =
        rhi::Has(device.QueryFormatSupport(rhi::Format::RGBA16Float),
                 rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled);
    const bool rg16Ok =
        rhi::Has(device.QueryFormatSupport(rhi::Format::RG16Float),
                 rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled);
    const bool r16Ok =
        rhi::Has(device.QueryFormatSupport(rhi::Format::R16Float),
                 rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled);

    // 2. Motion Blur (TileMax/NeighborMax + Bidirectional Gather)
    if (rgba16Ok && rg16Ok) {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kMotionBlurTileCompSpv), "main",
             "MotionBlurTileCS"},
            mbTileCs_);
        if (!r.ok()) { Shutdown(); return r; }

        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kMotionBlurCompSpv), "main",
             "MotionBlurGatherCS"},
            mbGatherCs_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 5> tileItems{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({tileItems, "MotionBlurTileBL"}, mbTileBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> tileLs{mbTileBL_};
        r = device.CreatePipelineLayout({tileLs, 16, "MotionBlurTilePL"}, mbTilePL_);
        if (!r.ok()) { Shutdown(); return r; }

        rhi::PipelineDesc tilePso{};
        tilePso.type = rhi::PipelineType::Compute;
        tilePso.computeShader = mbTileCs_;
        tilePso.layout = mbTilePL_;
        tilePso.debugName = "MotionBlurTilePSO";
        r = device.CreatePipeline(tilePso, mbTilePipeline_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 7> gatherItems{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({gatherItems, "MotionBlurGatherBL"}, mbGatherBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> gatherLs{mbGatherBL_};
        r = device.CreatePipelineLayout({gatherLs, 16, "MotionBlurGatherPL"}, mbGatherPL_);
        if (!r.ok()) { Shutdown(); return r; }

        rhi::PipelineDesc gatherPso{};
        gatherPso.type = rhi::PipelineType::Compute;
        gatherPso.computeShader = mbGatherCs_;
        gatherPso.layout = mbGatherPL_;
        gatherPso.debugName = "MotionBlurGatherPSO";
        r = device.CreatePipeline(gatherPso, mbGatherPipeline_);
        if (!r.ok()) { Shutdown(); return r; }

        motionBlurSupported_ = true;
    }

    // 3. Depth of Field (CoC + Half-Res Vogel Bokeh + Full-Res Composite)
    if (rgba16Ok && r16Ok) {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kDofCocCompSpv), "main", "DofCocCS"},
            dofCocCs_);
        if (!r.ok()) { Shutdown(); return r; }

        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kDofBokehCompSpv), "main", "DofBokehCS"},
            dofBokehCs_);
        if (!r.ok()) { Shutdown(); return r; }

        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kDofCompositeCompSpv), "main",
             "DofCompositeCS"},
            dofCompCs_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 4> cocItems{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({cocItems, "DofCocBL"}, dofCocBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> cocLs{dofCocBL_};
        r = device.CreatePipelineLayout({cocLs, 16, "DofCocPL"}, dofCocPL_);
        if (!r.ok()) { Shutdown(); return r; }

        rhi::PipelineDesc cocPso{};
        cocPso.type = rhi::PipelineType::Compute;
        cocPso.computeShader = dofCocCs_;
        cocPso.layout = dofCocPL_;
        cocPso.debugName = "DofCocPSO";
        r = device.CreatePipeline(cocPso, dofCocPipeline_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 4> bokehItems{{
            {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({bokehItems, "DofBokehBL"}, dofBokehBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> bokehLs{dofBokehBL_};
        r = device.CreatePipelineLayout({bokehLs, 16, "DofBokehPL"}, dofBokehPL_);
        if (!r.ok()) { Shutdown(); return r; }

        rhi::PipelineDesc bokehPso{};
        bokehPso.type = rhi::PipelineType::Compute;
        bokehPso.computeShader = dofBokehCs_;
        bokehPso.layout = dofBokehPL_;
        bokehPso.debugName = "DofBokehPSO";
        r = device.CreatePipeline(bokehPso, dofBokehPipeline_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 5> compItems{{
            {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({compItems, "DofCompBL"}, dofCompBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> compLs{dofCompBL_};
        r = device.CreatePipelineLayout({compLs, 16, "DofCompPL"}, dofCompPL_);
        if (!r.ok()) { Shutdown(); return r; }

        rhi::PipelineDesc compPso{};
        compPso.type = rhi::PipelineType::Compute;
        compPso.computeShader = dofCompCs_;
        compPso.layout = dofCompPL_;
        compPso.debugName = "DofCompPSO";
        r = device.CreatePipeline(compPso, dofCompPipeline_);
        if (!r.ok()) { Shutdown(); return r; }

        dofSupported_ = true;
    }

    return rhi::Result::Success();
}

void CinematicPostPass::DestroyMotionTargets() {
    if (!device_) return;
    if (tileMaxView_.IsValid()) { (void)device_->Destroy(tileMaxView_); tileMaxView_ = {}; }
    if (tileMaxTex_.IsValid()) { (void)device_->Destroy(tileMaxTex_); tileMaxTex_ = {}; }
    if (neighborMaxView_.IsValid()) { (void)device_->Destroy(neighborMaxView_); neighborMaxView_ = {}; }
    if (neighborMaxTex_.IsValid()) { (void)device_->Destroy(neighborMaxTex_); neighborMaxTex_ = {}; }
    motionW_ = motionH_ = tileW_ = tileH_ = 0;
}

void CinematicPostPass::DestroyDofTargets() {
    if (!device_) return;
    if (cocView_.IsValid()) { (void)device_->Destroy(cocView_); cocView_ = {}; }
    if (cocTex_.IsValid()) { (void)device_->Destroy(cocTex_); cocTex_ = {}; }
    if (bokehHalfView_.IsValid()) { (void)device_->Destroy(bokehHalfView_); bokehHalfView_ = {}; }
    if (bokehHalfTex_.IsValid()) { (void)device_->Destroy(bokehHalfTex_); bokehHalfTex_ = {}; }
    dofW_ = dofH_ = bokehHalfW_ = bokehHalfH_ = 0;
}

void CinematicPostPass::Shutdown() {
    if (!device_) return;
    DestroyMotionTargets();
    DestroyDofTargets();

    auto destroyH = [&](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    for (uint32_t i = 0; i < kLutCount; ++i) {
        destroyH(lutViews_[i]);
        destroyH(lutTextures_[i]);
    }
    destroyH(dofCompPipeline_);
    destroyH(dofBokehPipeline_);
    destroyH(dofCocPipeline_);
    destroyH(dofCompPL_);
    destroyH(dofBokehPL_);
    destroyH(dofCocPL_);
    destroyH(dofCompBL_);
    destroyH(dofBokehBL_);
    destroyH(dofCocBL_);
    destroyH(dofCompCs_);
    destroyH(dofBokehCs_);
    destroyH(dofCocCs_);

    destroyH(mbGatherPipeline_);
    destroyH(mbTilePipeline_);
    destroyH(mbGatherPL_);
    destroyH(mbTilePL_);
    destroyH(mbGatherBL_);
    destroyH(mbTileBL_);
    destroyH(mbGatherCs_);
    destroyH(mbTileCs_);

    destroyH(linearClampSampler_);
    destroyH(pointClampSampler_);

    motionBlurSupported_ = false;
    dofSupported_ = false;
    lutSupported_ = false;
    device_ = nullptr;
}

rhi::Result CinematicPostPass::EnsureTargets(uint32_t displayWidth, uint32_t displayHeight,
                                             bool needMotionBlur, bool needDof) {
    if (!device_) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState, "CinematicPostPass uninitialized");
    }
    const uint32_t w = std::max(1u, displayWidth);
    const uint32_t h = std::max(1u, displayHeight);

    if (needMotionBlur && motionBlurSupported_ &&
        (!tileMaxTex_.IsValid() || motionW_ != w || motionH_ != h)) {
        DestroyMotionTargets();
        const uint32_t tw = std::max(1u, (w + kMotionTileSize - 1u) / kMotionTileSize);
        const uint32_t th = std::max(1u, (h + kMotionTileSize - 1u) / kMotionTileSize);

        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::RG16Float;
        td.extent = {tw, th, 1};
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage;
        td.debugName = "MotionBlurTileMax";
        rhi::Result r = device_->CreateTexture(td, tileMaxTex_);
        if (!r.ok()) return r;
        r = device_->CreateTextureView(
            {tileMaxTex_, rhi::TextureViewType::Texture2D, rhi::Format::RG16Float}, tileMaxView_);
        if (!r.ok()) return r;

        td.debugName = "MotionBlurNeighborMax";
        r = device_->CreateTexture(td, neighborMaxTex_);
        if (!r.ok()) return r;
        r = device_->CreateTextureView(
            {neighborMaxTex_, rhi::TextureViewType::Texture2D, rhi::Format::RG16Float},
            neighborMaxView_);
        if (!r.ok()) return r;

        motionW_ = w;
        motionH_ = h;
        tileW_ = tw;
        tileH_ = th;
    }

    if (needDof && dofSupported_ && (!cocTex_.IsValid() || dofW_ != w || dofH_ != h)) {
        DestroyDofTargets();
        const uint32_t hw = std::max(1u, (w + 1u) / 2u);
        const uint32_t hh = std::max(1u, (h + 1u) / 2u);

        rhi::TextureDesc cd{};
        cd.type = rhi::TextureType::Texture2D;
        cd.format = rhi::Format::R16Float;
        cd.extent = {w, h, 1};
        cd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage;
        cd.debugName = "DofSignedCoc";
        rhi::Result r = device_->CreateTexture(cd, cocTex_);
        if (!r.ok()) return r;
        r = device_->CreateTextureView(
            {cocTex_, rhi::TextureViewType::Texture2D, rhi::Format::R16Float}, cocView_);
        if (!r.ok()) return r;

        rhi::TextureDesc bd{};
        bd.type = rhi::TextureType::Texture2D;
        bd.format = rhi::Format::RGBA16Float;
        bd.extent = {hw, hh, 1};
        bd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage;
        bd.debugName = "DofBokehHalf";
        r = device_->CreateTexture(bd, bokehHalfTex_);
        if (!r.ok()) return r;
        r = device_->CreateTextureView(
            {bokehHalfTex_, rhi::TextureViewType::Texture2D, rhi::Format::RGBA16Float},
            bokehHalfView_);
        if (!r.ok()) return r;

        dofW_ = w;
        dofH_ = h;
        bokehHalfW_ = hw;
        bokehHalfH_ = hh;
    }

    return rhi::Result::Success();
}

rhi::Result CinematicPostPass::RecordMotionBlurTileMax(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache, rhi::Handle<rhi::Buffer> cameraUbo,
    rhi::Handle<rhi::TextureView> velocityView, rhi::Handle<rhi::TextureView> depthView,
    rhi::Handle<rhi::TextureView> fallbackBlackView, bool hasVelocityTex, float shutterScale,
    float maxBlurPixels, uint32_t displayWidth, uint32_t displayHeight) const {
    if (!motionBlurSupported_ || !tileMaxView_.IsValid()) {
        return rhi::Result::Success();
    }

    const rhi::Handle<rhi::TextureView> velBind =
        (hasVelocityTex && velocityView.IsValid()) ? velocityView : fallbackBlackView;
    const float maxVelUv =
        maxBlurPixels / static_cast<float>(std::max(1u, std::min(displayWidth, displayHeight)));

    std::array<rhi::BindingItem, 5> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].textureView = velBind;
    items[2].binding = 2;
    items[2].textureView = depthView;
    items[3].binding = 3;
    items[3].sampler = pointClampSampler_;
    items[4].binding = 4;
    items[4].textureView = tileMaxView_;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {mbTileBL_, items, "MotionBlurTileMaxSet"},
        {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    struct Pc {
        uint32_t passMode;
        uint32_t useVelocityTex;
        float maxVelUv;
        float shutterScale;
    } pc{0u, (hasVelocityTex && velocityView.IsValid()) ? 1u : 0u, maxVelUv, shutterScale};

    cmd.SetPipeline(mbTilePipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(&pc, 1)));
    cmd.Dispatch((tileW_ + 7u) / 8u, (tileH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result CinematicPostPass::RecordMotionBlurNeighborMax(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache, rhi::Handle<rhi::Buffer> cameraUbo,
    rhi::Handle<rhi::TextureView> depthView, float shutterScale, float maxBlurPixels,
    uint32_t displayWidth, uint32_t displayHeight) const {
    if (!motionBlurSupported_ || !tileMaxView_.IsValid() || !neighborMaxView_.IsValid()) {
        return rhi::Result::Success();
    }

    const float maxVelUv =
        maxBlurPixels / static_cast<float>(std::max(1u, std::min(displayWidth, displayHeight)));

    std::array<rhi::BindingItem, 5> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].textureView = tileMaxView_;
    items[2].binding = 2;
    items[2].textureView = depthView;
    items[3].binding = 3;
    items[3].sampler = pointClampSampler_;
    items[4].binding = 4;
    items[4].textureView = neighborMaxView_;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {mbTileBL_, items, "MotionBlurNeighborMaxSet"},
        {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    struct Pc {
        uint32_t passMode;
        uint32_t useVelocityTex;
        float maxVelUv;
        float shutterScale;
    } pc{1u, 0u, maxVelUv, shutterScale};

    cmd.SetPipeline(mbTilePipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(&pc, 1)));
    cmd.Dispatch((tileW_ + 7u) / 8u, (tileH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result CinematicPostPass::RecordMotionBlurGather(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache, rhi::Handle<rhi::Buffer> cameraUbo,
    rhi::Handle<rhi::TextureView> hdrInView, rhi::Handle<rhi::TextureView> velocityView,
    rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> fallbackBlackView,
    rhi::Handle<rhi::TextureView> outHdrView, bool hasVelocityTex, float shutterScale,
    float maxBlurPixels, float framePhase, uint32_t displayWidth, uint32_t displayHeight) const {
    if (!motionBlurSupported_ || !neighborMaxView_.IsValid()) {
        return rhi::Result::Success();
    }

    const rhi::Handle<rhi::TextureView> velBind =
        (hasVelocityTex && velocityView.IsValid()) ? velocityView : fallbackBlackView;

    std::array<rhi::BindingItem, 7> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].textureView = hdrInView;
    items[2].binding = 2;
    items[2].textureView = velBind;
    items[3].binding = 3;
    items[3].textureView = neighborMaxView_;
    items[4].binding = 4;
    items[4].textureView = depthView;
    items[5].binding = 5;
    items[5].sampler = linearClampSampler_;
    items[6].binding = 6;
    items[6].textureView = outHdrView;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {mbGatherBL_, items, "MotionBlurGatherSet"},
        {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    const float pc[4] = {shutterScale, maxBlurPixels,
                         (hasVelocityTex && velocityView.IsValid()) ? 1.0f : 0.0f, framePhase};
    cmd.SetPipeline(mbGatherPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((displayWidth + 7u) / 8u, (displayHeight + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result CinematicPostPass::RecordDofCoc(rhi::CommandList& cmd,
                                            rhi::DescriptorCache& descriptorCache,
                                            rhi::Handle<rhi::Buffer> cameraUbo,
                                            rhi::Handle<rhi::TextureView> depthView,
                                            float focusDistance, float focusRange,
                                            float nearRangeScale, float maxCoc) const {
    if (!dofSupported_ || !cocView_.IsValid()) {
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 4> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].textureView = depthView;
    items[2].binding = 2;
    items[2].sampler = pointClampSampler_;
    items[3].binding = 3;
    items[3].textureView = cocView_;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {dofCocBL_, items, "DofCocSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    const float pc[4] = {focusDistance, focusRange, nearRangeScale, maxCoc};
    cmd.SetPipeline(dofCocPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((dofW_ + 7u) / 8u, (dofH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result CinematicPostPass::RecordDofBokeh(rhi::CommandList& cmd,
                                              rhi::DescriptorCache& descriptorCache,
                                              rhi::Handle<rhi::TextureView> hdrInView,
                                              float maxRadiusPx, float bokehBoost,
                                              float framePhase) const {
    if (!dofSupported_ || !cocView_.IsValid() || !bokehHalfView_.IsValid()) {
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 4> items{};
    items[0].binding = 0;
    items[0].textureView = hdrInView;
    items[1].binding = 1;
    items[1].textureView = cocView_;
    items[2].binding = 2;
    items[2].sampler = linearClampSampler_;
    items[3].binding = 3;
    items[3].textureView = bokehHalfView_;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {dofBokehBL_, items, "DofBokehSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    const float pc[4] = {maxRadiusPx, bokehBoost, framePhase, 0.0f};
    cmd.SetPipeline(dofBokehPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((bokehHalfW_ + 7u) / 8u, (bokehHalfH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result CinematicPostPass::RecordDofComposite(rhi::CommandList& cmd,
                                                  rhi::DescriptorCache& descriptorCache,
                                                  rhi::Handle<rhi::TextureView> sharpHdrView,
                                                  rhi::Handle<rhi::TextureView> outHdrView,
                                                  float strength, bool debugCocOnly) const {
    if (!dofSupported_ || !cocView_.IsValid() || !bokehHalfView_.IsValid()) {
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 5> items{};
    items[0].binding = 0;
    items[0].textureView = sharpHdrView;
    items[1].binding = 1;
    items[1].textureView = bokehHalfView_;
    items[2].binding = 2;
    items[2].textureView = cocView_;
    items[3].binding = 3;
    items[3].sampler = linearClampSampler_;
    items[4].binding = 4;
    items[4].textureView = outHdrView;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {dofCompBL_, items, "DofCompSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    const float pc[4] = {strength, debugCocOnly ? 1.0f : 0.0f, 0.0f, 0.0f};
    cmd.SetPipeline(dofCompPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((dofW_ + 7u) / 8u, (dofH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
