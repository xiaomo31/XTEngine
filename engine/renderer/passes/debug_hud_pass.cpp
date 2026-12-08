#include "engine/renderer/passes/debug_hud_pass.h"
#include "engine/renderer/generated/compiled_shaders.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace renderer::passes {
namespace {

constexpr uint32_t kAtlasWidth = 128;
constexpr uint32_t kAtlasHeight = 64;
constexpr uint32_t kCellSize = 8;
constexpr uint32_t kAtlasCols = kAtlasWidth / kCellSize;  // 16
constexpr uint32_t kMaxHudVertices = 65536;
constexpr uint64_t kPooledHudBufferBytes = kMaxHudVertices * sizeof(HudVertex);  // 2 MB 固定池桶（兼容交互 UI 合批）

// 紧凑 5x7 ASCII 位图字库（每行低 5 bit，高位在左：0x10..0x01），覆盖 0x20..0x7E 共 95 字符 + 1 个 CJK 图标
static constexpr uint8_t kGlyph5x7[96][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x04,0x04,0x04,0x04,0x04,0x00,0x04}, // '!'
    {0x0A,0x0A,0x0A,0x00,0x00,0x00,0x00}, // '"'
    {0x0A,0x1F,0x0A,0x0A,0x1F,0x0A,0x00}, // '#'
    {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, // '$'
    {0x18,0x19,0x02,0x04,0x08,0x13,0x03}, // '%'
    {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D}, // '&'
    {0x04,0x04,0x08,0x00,0x00,0x00,0x00}, // '\''
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, // '('
    {0x08,0x04,0x02,0x02,0x02,0x04,0x08}, // ')'
    {0x00,0x04,0x15,0x0E,0x15,0x04,0x00}, // '*'
    {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, // '+'
    {0x00,0x00,0x00,0x00,0x04,0x04,0x08}, // ','
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, // '-'
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, // '.'
    {0x01,0x02,0x02,0x04,0x08,0x08,0x10}, // '/'
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, // '0'
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, // '1'
    {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, // '2'
    {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E}, // '3'
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, // '4'
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, // '5'
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, // '6'
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, // '7'
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, // '8'
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, // '9'
    {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}, // ':'
    {0x00,0x0C,0x0C,0x00,0x0C,0x04,0x08}, // ';'
    {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, // '<'
    {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}, // '='
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, // '>'
    {0x0E,0x11,0x01,0x02,0x04,0x00,0x04}, // '?'
    {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, // '@'
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, // 'A'
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, // 'B'
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, // 'C'
    {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, // 'D'
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, // 'E'
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, // 'F'
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, // 'G'
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, // 'H'
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, // 'I'
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, // 'J'
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, // 'K'
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, // 'L'
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, // 'M'
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, // 'N'
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, // 'O'
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, // 'P'
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, // 'Q'
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, // 'R'
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, // 'S'
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, // 'T'
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, // 'U'
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, // 'V'
    {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, // 'W'
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, // 'X'
    {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, // 'Y'
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, // 'Z'
    {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, // '['
    {0x10,0x08,0x08,0x04,0x02,0x02,0x01}, // '\\'
    {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}, // ']'
    {0x04,0x0A,0x11,0x00,0x00,0x00,0x00}, // '^'
    {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}, // '_'
    {0x08,0x04,0x02,0x00,0x00,0x00,0x00}, // '`'
    {0x00,0x00,0x0E,0x01,0x0F,0x11,0x0F}, // 'a'
    {0x10,0x10,0x16,0x19,0x11,0x11,0x1E}, // 'b'
    {0x00,0x00,0x0E,0x10,0x10,0x11,0x0E}, // 'c'
    {0x01,0x01,0x0D,0x13,0x11,0x11,0x0F}, // 'd'
    {0x00,0x00,0x0E,0x11,0x1F,0x10,0x0E}, // 'e'
    {0x06,0x09,0x08,0x1C,0x08,0x08,0x08}, // 'f'
    {0x00,0x0F,0x11,0x11,0x0F,0x01,0x0E}, // 'g'
    {0x10,0x10,0x16,0x19,0x11,0x11,0x11}, // 'h'
    {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E}, // 'i'
    {0x02,0x00,0x06,0x02,0x02,0x12,0x0C}, // 'j'
    {0x10,0x10,0x12,0x14,0x18,0x14,0x12}, // 'k'
    {0x0C,0x04,0x04,0x04,0x04,0x04,0x0E}, // 'l'
    {0x00,0x00,0x1A,0x15,0x15,0x11,0x11}, // 'm'
    {0x00,0x00,0x16,0x19,0x11,0x11,0x11}, // 'n'
    {0x00,0x00,0x0E,0x11,0x11,0x11,0x0E}, // 'o'
    {0x00,0x00,0x1E,0x11,0x1E,0x10,0x10}, // 'p'
    {0x00,0x00,0x0D,0x13,0x0F,0x01,0x01}, // 'q'
    {0x00,0x00,0x16,0x19,0x10,0x10,0x10}, // 'r'
    {0x00,0x00,0x0E,0x10,0x0E,0x01,0x1E}, // 's'
    {0x08,0x08,0x1C,0x08,0x08,0x09,0x06}, // 't'
    {0x00,0x00,0x11,0x11,0x11,0x13,0x0D}, // 'u'
    {0x00,0x00,0x11,0x11,0x11,0x0A,0x04}, // 'v'
    {0x00,0x00,0x11,0x11,0x15,0x15,0x0A}, // 'w'
    {0x00,0x00,0x11,0x0A,0x04,0x0A,0x11}, // 'x'
    {0x00,0x00,0x11,0x11,0x0F,0x01,0x0E}, // 'y'
    {0x00,0x00,0x1F,0x02,0x04,0x08,0x1F}, // 'z'
    {0x02,0x04,0x04,0x08,0x04,0x04,0x02}, // '{'
    {0x04,0x04,0x04,0x04,0x04,0x04,0x04}, // '|'
    {0x08,0x04,0x04,0x02,0x04,0x04,0x08}, // '}'
    {0x00,0x08,0x15,0x02,0x00,0x00,0x00}, // '~'
    {0x1F,0x15,0x1F,0x15,0x1F,0x11,0x1F}, // [95] 非 ASCII (UTF-8 CJK 等) 紧凑方块字形标记
};

struct RgbaColor {
    float r, g, b, a;
};

void PushQuad(std::vector<HudVertex>& dst, float x0, float y0, float x1, float y1,
              float u0, float v0, float u1, float v1, const RgbaColor& c) {
    if (dst.size() + 6 > kMaxHudVertices) return;
    dst.push_back({x0, y0, u0, v0, c.r, c.g, c.b, c.a});
    dst.push_back({x1, y0, u1, v0, c.r, c.g, c.b, c.a});
    dst.push_back({x1, y1, u1, v1, c.r, c.g, c.b, c.a});
    dst.push_back({x0, y0, u0, v0, c.r, c.g, c.b, c.a});
    dst.push_back({x1, y1, u1, v1, c.r, c.g, c.b, c.a});
    dst.push_back({x0, y1, u0, v1, c.r, c.g, c.b, c.a});
}

void PushSolidRect(std::vector<HudVertex>& dst, float x, float y, float w, float h,
                   const RgbaColor& c) {
    // 槽位 96 (col=0, row=6, 像素 [0..7, 48..55]) 填充全白实心块，采样中心区域防止边缘渗色
    constexpr float u0 = 2.0f / static_cast<float>(kAtlasWidth);
    constexpr float u1 = 6.0f / static_cast<float>(kAtlasWidth);
    constexpr float v0 = (6.0f * kCellSize + 2.0f) / static_cast<float>(kAtlasHeight);
    constexpr float v1 = (6.0f * kCellSize + 6.0f) / static_cast<float>(kAtlasHeight);
    PushQuad(dst, x, y, x + w, y + h, u0, v0, u1, v1, c);
}

float PushUtf8Text(std::vector<HudVertex>& dst, float startX, float startY, float scale,
                   const char* text, const RgbaColor& c, uint32_t maxBytes = UINT32_MAX) {
    if (!text) return startX;
    float penX = startX;
    const float glyphW = 5.0f * scale;
    const float glyphH = 7.0f * scale;
    const float advanceX = 6.0f * scale;

    for (uint32_t i = 0; text[i] != '\0' && i < maxBytes; ++i) {
        const uint8_t ch = static_cast<uint8_t>(text[i]);
        if ((ch & 0xC0u) == 0x80u) {
            // UTF-8 后续字节跳过（首字节已渲染 1 个 CJK 方块标记）
            continue;
        }
        uint32_t glyphIdx = 0;
        if (ch >= 0x20u && ch <= 0x7Eu) {
            glyphIdx = ch - 0x20u;
        } else if (ch >= 0x80u) {
            glyphIdx = 95u;
        } else {
            penX += advanceX;
            continue;
        }

        if (glyphIdx != 0) {
            const uint32_t col = glyphIdx % kAtlasCols;
            const uint32_t row = glyphIdx / kAtlasCols;
            const float px = static_cast<float>(col * kCellSize + 1);
            const float py = static_cast<float>(row * kCellSize + 1);
            const float u0 = px / static_cast<float>(kAtlasWidth);
            const float u1 = (px + 5.0f) / static_cast<float>(kAtlasWidth);
            const float v0 = py / static_cast<float>(kAtlasHeight);
            const float v1 = (py + 7.0f) / static_cast<float>(kAtlasHeight);
            PushQuad(dst, penX, startY, penX + glyphW, startY + glyphH, u0, v0, u1, v1, c);
        }
        penX += advanceX;
    }
    return penX;
}

}  // namespace

DebugHudPass::~DebugHudPass() { Shutdown(); }

rhi::Result DebugHudPass::Initialize(rhi::Device& device, rhi::Format targetFormat) {
    Shutdown();
    device_ = &device;

    // 1. 程序化生成 128x64 RGBA8Unorm 字库与实心块图集
    std::vector<uint8_t> atlasPixels(kAtlasWidth * kAtlasHeight * 4, 0u);
    auto setPixel = [&](uint32_t x, uint32_t y, uint8_t alpha) {
        if (x >= kAtlasWidth || y >= kAtlasHeight) return;
        size_t off = (static_cast<size_t>(y) * kAtlasWidth + x) * 4;
        atlasPixels[off + 0] = 255u;
        atlasPixels[off + 1] = 255u;
        atlasPixels[off + 2] = 255u;
        atlasPixels[off + 3] = alpha;
    };

    for (uint32_t gi = 0; gi < 96u; ++gi) {
        const uint32_t col = gi % kAtlasCols;
        const uint32_t row = gi / kAtlasCols;
        const uint32_t baseX = col * kCellSize + 1;
        const uint32_t baseY = row * kCellSize + 1;
        for (uint32_t ry = 0; ry < 7u; ++ry) {
            const uint8_t bits = kGlyph5x7[gi][ry];
            for (uint32_t rx = 0; rx < 5u; ++rx) {
                if ((bits & (0x10u >> rx)) != 0) {
                    setPixel(baseX + rx, baseY + ry, 255u);
                }
            }
        }
    }
    // 槽位 96 (col=0, row=6) 填充 8x8 纯白实心块供 UI 矩形使用
    for (uint32_t ry = 0; ry < kCellSize; ++ry) {
        for (uint32_t rx = 0; rx < kCellSize; ++rx) {
            setPixel(rx, 6u * kCellSize + ry, 255u);
        }
    }

    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kAtlasWidth, kAtlasHeight, 1};
    td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    td.debugName = "DebugHudFontAtlas";
    rhi::Result r = device.CreateTexture(td, fontAtlasTex_);
    if (!r.ok()) return r;

    rhi::TextureViewDesc tvd{};
    tvd.texture = fontAtlasTex_;
    tvd.viewType = rhi::TextureViewType::Texture2D;
    tvd.format = rhi::Format::RGBA8Unorm;
    tvd.debugName = "DebugHudFontAtlasView";
    r = device.CreateTextureView(tvd, fontAtlasView_);
    if (!r.ok()) return r;

    rhi::UploadTextureDesc upDesc{};
    upDesc.texture = fontAtlasTex_;
    upDesc.extent = {kAtlasWidth, kAtlasHeight, 1};
    upDesc.data = atlasPixels.data();
    upDesc.dataSize = atlasPixels.size();
    r = device.GetUploadManager()->UploadTexture(upDesc);
    if (!r.ok()) return r;
    atlasNeedsInitialBarrier_ = true;

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.debugName = "DebugHudNearestSampler";
    r = device.CreateSampler(sd, nearestSampler_);
    if (!r.ok()) return r;

    // 1.5 E12：创建初始 4x4 零填充 R8Unorm SDF 图集占位纹理与双线性采样器
    rhi::SamplerDesc lsd{};
    lsd.minFilter = rhi::Filter::Linear;
    lsd.magFilter = rhi::Filter::Linear;
    lsd.mipFilter = rhi::Filter::Nearest;
    lsd.addressU = rhi::AddressMode::ClampToEdge;
    lsd.addressV = rhi::AddressMode::ClampToEdge;
    lsd.debugName = "DebugHudSdfLinearSampler";
    r = device.CreateSampler(lsd, linearSampler_);
    if (!r.ok()) return r;

    r = EnsureSdfAtlasTexture(4u, 4u);
    if (!r.ok()) return r;
    const std::array<uint8_t, 16> zeroSdf{};
    rhi::UploadTextureDesc upSdf{};
    upSdf.texture = sdfAtlasTex_;
    upSdf.extent = {4u, 4u, 1u};
    upSdf.data = zeroSdf.data();
    upSdf.dataSize = zeroSdf.size();
    r = device.GetUploadManager()->UploadTexture(upSdf);
    if (!r.ok()) return r;
    sdfAtlasNeedsInitialBarrier_ = true;

    // 2. 创建 SDF + 位图单 DrawCall 合批着色器与管线布局
    const auto lang = device.GetCaps().shaderLanguage;
    r = device.CreateShader(
        {rhi::ShaderStage::Vertex, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kHudSdfVertSpv), "main", "DebugHudSdfVS"},
        hudVs_);
    if (!r.ok()) return r;

    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kHudSdfFragSpv), "main", "DebugHudSdfFS"},
        hudFs_);
    if (!r.ok()) return r;

    std::array<rhi::BindingLayoutItem, 4> items{{
        {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {1, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {3, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Fragment, false, {}},
    }};
    r = device.CreateBindingLayout({items, "DebugHudSdfBL"}, bindingLayout_);
    if (!r.ok()) return r;

    std::array<rhi::Handle<rhi::BindingLayout>, 1> setLayouts{bindingLayout_};
    r = device.CreatePipelineLayout({setLayouts, 16, "DebugHudPL"}, pipelineLayout_);
    if (!r.ok()) return r;

    return RebuildPipeline(targetFormat);
}

rhi::Result DebugHudPass::EnsureSdfAtlasTexture(uint32_t width, uint32_t height) {
    if (!device_ || width == 0 || height == 0) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "Invalid SDF atlas dimensions");
    }
    if (sdfAtlasTex_.IsValid() && sdfAtlasW_ == width && sdfAtlasH_ == height) {
        return rhi::Result::Success();
    }
    if (sdfAtlasTex_.IsValid() || sdfAtlasView_.IsValid()) {
        // 延迟至 Shutdown 销毁旧占位图集，避免在途帧与 DescriptorCache 产生悬空引用（零 WaitIdle）
        retiredSdfTextures_.push_back({sdfAtlasTex_, sdfAtlasView_});
        sdfAtlasTex_ = {};
        sdfAtlasView_ = {};
    }

    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::R8Unorm;
    td.extent = {width, height, 1u};
    td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    td.debugName = "DebugHudSdfFontAtlas";
    rhi::Result r = device_->CreateTexture(td, sdfAtlasTex_);
    if (!r.ok()) return r;

    rhi::TextureViewDesc tvd{};
    tvd.texture = sdfAtlasTex_;
    tvd.viewType = rhi::TextureViewType::Texture2D;
    tvd.format = rhi::Format::R8Unorm;
    tvd.debugName = "DebugHudSdfFontAtlasView";
    r = device_->CreateTextureView(tvd, sdfAtlasView_);
    if (!r.ok()) {
        (void)device_->Destroy(sdfAtlasTex_);
        sdfAtlasTex_ = {};
        return r;
    }

    sdfAtlasW_ = width;
    sdfAtlasH_ = height;
    sdfTexInitialized_ = false;
    return rhi::Result::Success();
}

void DebugHudPass::StageSdfAtlas(uint32_t width, uint32_t height,
                                 std::span<const uint8_t> r8Pixels) {
    if (width == 0 || height == 0 ||
        r8Pixels.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
        return;
    }
    pendingSdfW_ = width;
    pendingSdfH_ = height;
    pendingSdfPixels_.assign(r8Pixels.begin(), r8Pixels.end());
    sdfUploadPending_ = true;
}

rhi::Result DebugHudPass::PrepareSdfAtlasUpload(rhi::ResourcePool& resourcePool,
                                                rhi::Handle<rhi::Buffer>& outPooledStaging) {
    outPooledStaging = {};
    if (!device_ || !sdfUploadPending_ || pendingSdfPixels_.empty()) {
        return rhi::Result::Success();
    }
    rhi::Result r = EnsureSdfAtlasTexture(pendingSdfW_, pendingSdfH_);
    if (!r.ok()) return r;

    rhi::BufferDesc sd{};
    sd.size = static_cast<uint64_t>(pendingSdfPixels_.size());
    sd.usage = rhi::BufferUsage::CopySrc;
    sd.memory = rhi::MemoryType::Upload;
    sd.debugName = "PooledHudSdfAtlasStaging";
    r = resourcePool.AcquireBuffer(sd, outPooledStaging);
    if (!r.ok()) return r;

    void* mapped = nullptr;
    r = device_->MapBuffer(outPooledStaging, &mapped);
    if (!r.ok()) return r;
    std::memcpy(mapped, pendingSdfPixels_.data(), pendingSdfPixels_.size());
    device_->UnmapBuffer(outPooledStaging);
    return rhi::Result::Success();
}

rhi::Result DebugHudPass::RebuildPipeline(rhi::Format targetFormat) {
    if (!device_ || targetFormat == rhi::Format::Undefined) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "Invalid HUD targetFormat");
    }
    if (pipeline_.IsValid()) {
        (void)device_->Destroy(pipeline_);
        pipeline_ = {};
    }

    std::array<rhi::Format, 1> rtFormats{targetFormat};
    std::array<rhi::VertexBinding, 1> vBindings{{{0, sizeof(HudVertex), false, 1}}};
    std::array<rhi::VertexAttribute, 3> vAttribs{{
        {0, 0, rhi::Format::RG32Float, 0},
        {1, 0, rhi::Format::RG32Float, 8},
        {2, 0, rhi::Format::RGBA32Float, 16},
    }};

    rhi::BlendTargetState alphaBlend{};
    alphaBlend.blendEnable = true;
    alphaBlend.srcColor = rhi::BlendFactor::SrcAlpha;
    alphaBlend.dstColor = rhi::BlendFactor::OneMinusSrcAlpha;
    alphaBlend.colorOp = rhi::BlendOp::Add;
    alphaBlend.srcAlpha = rhi::BlendFactor::One;
    alphaBlend.dstAlpha = rhi::BlendFactor::OneMinusSrcAlpha;
    alphaBlend.alphaOp = rhi::BlendOp::Add;
    std::array<rhi::BlendTargetState, 1> blendTargets{alphaBlend};

    rhi::PipelineDesc pd{};
    pd.type = rhi::PipelineType::Graphics;
    pd.vertexShader = hudVs_;
    pd.fragmentShader = hudFs_;
    pd.layout = pipelineLayout_;
    pd.vertexInput = {vBindings, vAttribs};
    pd.rasterizer.cullMode = rhi::CullMode::None;
    pd.blend.targets = blendTargets;
    pd.renderTargetFormats = rtFormats;
    pd.debugName = "DebugHudAlphaPSO";

    rhi::Result r = device_->CreatePipeline(pd, pipeline_);
    if (r.ok()) {
        currentTargetFormat_ = targetFormat;
    }
    return r;
}

rhi::Result DebugHudPass::EnsureTargetFormat(rhi::Format targetFormat) {
    if (targetFormat == currentTargetFormat_ && pipeline_.IsValid()) {
        return rhi::Result::Success();
    }
    return RebuildPipeline(targetFormat);
}

void DebugHudPass::Shutdown() {
    if (!device_) return;
    if (pipeline_.IsValid()) {
        (void)device_->Destroy(pipeline_);
        pipeline_ = {};
    }
    if (pipelineLayout_.IsValid()) {
        (void)device_->Destroy(pipelineLayout_);
        pipelineLayout_ = {};
    }
    if (bindingLayout_.IsValid()) {
        (void)device_->Destroy(bindingLayout_);
        bindingLayout_ = {};
    }
    if (hudFs_.IsValid()) {
        (void)device_->Destroy(hudFs_);
        hudFs_ = {};
    }
    if (hudVs_.IsValid()) {
        (void)device_->Destroy(hudVs_);
        hudVs_ = {};
    }
    if (linearSampler_.IsValid()) {
        (void)device_->Destroy(linearSampler_);
        linearSampler_ = {};
    }
    if (sdfAtlasView_.IsValid()) {
        (void)device_->Destroy(sdfAtlasView_);
        sdfAtlasView_ = {};
    }
    if (sdfAtlasTex_.IsValid()) {
        (void)device_->Destroy(sdfAtlasTex_);
        sdfAtlasTex_ = {};
    }
    for (auto& rt : retiredSdfTextures_) {
        if (rt.view.IsValid()) (void)device_->Destroy(rt.view);
        if (rt.tex.IsValid()) (void)device_->Destroy(rt.tex);
    }
    retiredSdfTextures_.clear();
    if (nearestSampler_.IsValid()) {
        (void)device_->Destroy(nearestSampler_);
        nearestSampler_ = {};
    }
    if (fontAtlasView_.IsValid()) {
        (void)device_->Destroy(fontAtlasView_);
        fontAtlasView_ = {};
    }
    if (fontAtlasTex_.IsValid()) {
        (void)device_->Destroy(fontAtlasTex_);
        fontAtlasTex_ = {};
    }
    currentTargetFormat_ = rhi::Format::Undefined;
    atlasNeedsInitialBarrier_ = false;
    sdfAtlasNeedsInitialBarrier_ = false;
    sdfTexInitialized_ = false;
    sdfUploadPending_ = false;
    sdfAtlasW_ = 0;
    sdfAtlasH_ = 0;
    pendingSdfW_ = 0;
    pendingSdfH_ = 0;
    pendingSdfPixels_.clear();
    lastVertexCount_ = 0;
    device_ = nullptr;
}

rhi::Result DebugHudPass::PrepareFrameVertices(rhi::ResourcePool& resourcePool,
                                               uint32_t fbWidth, uint32_t fbHeight,
                                               const HudOverlayData& data,
                                               rhi::Handle<rhi::Buffer>& outPooledVb,
                                               std::span<const HudVertex> extraVertices) {
    outPooledVb = {};
    if (!device_) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState, "DebugHudPass not initialized");
    }

    cpuVertices_.clear();
    cpuVertices_.reserve(3072);

    if (!data.suppressDefaultPanel) {
    const float scale = (fbWidth >= 640 && fbHeight >= 360) ? 2.0f : 1.0f;
    const float pad = 6.0f * scale;
    const float lineStep = 10.0f * scale;
    const bool showM20Row = data.lodActive || !data.compressedTexLabel.empty() ||
                            data.visBufferActive || data.atmosphereActive ||
                            data.volumetricCloudsActive || data.oceanActive ||
                            data.particlesActive || data.terrainActive;
    const float panelW = std::min<float>(static_cast<float>(fbWidth) - 2.0f * pad, 244.0f * scale);
    const float panelH = std::min<float>(static_cast<float>(fbHeight) - 2.0f * pad,
                                         (showM20Row ? 106.0f : 96.0f) * scale);

    // 1. 顶部半透明深色统计面板与高亮边框条
    PushSolidRect(cpuVertices_, pad, pad, panelW, panelH, {0.05f, 0.08f, 0.14f, 0.80f});
    PushSolidRect(cpuVertices_, pad, pad, panelW, 2.0f * scale, {0.22f, 0.72f, 0.98f, 0.95f});

    char lineBuf[160]{};
    const float fps = (data.deltaTimeMs > 0.05f) ? (1000.0f / data.deltaTimeMs) : 0.0f;
    std::snprintf(lineBuf, sizeof(lineBuf), "FRAME %llu | %.1f FPS (%.2fms)",
                  static_cast<unsigned long long>(data.frameIndex), fps, data.deltaTimeMs);
    PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale, scale, lineBuf,
                 {0.92f, 0.97f, 1.0f, 1.0f});

    std::snprintf(lineBuf, sizeof(lineBuf), "CAM (%.1f,%.1f,%.1f) Y:%.0f P:%.0f",
                  data.cameraPos[0], data.cameraPos[1], data.cameraPos[2], data.cameraYawDeg,
                  data.cameraPitchDeg);
    PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale + lineStep, scale, lineBuf,
                 {0.68f, 0.92f, 0.75f, 1.0f});

    const char* cullModeStr =
        data.meshletActive ? "TASK-MS" : (data.gpuDrivenActive ? "GPU-IND" : "CPU-FB");
    std::snprintf(lineBuf, sizeof(lineBuf), "CULL [%s] %u/%u | MT:%s", cullModeStr,
                  data.visibleInstances, data.totalInstances,
                  data.parallelRecording ? "ON" : "OFF");
    PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale + 2.0f * lineStep, scale,
                 lineBuf, {1.0f, 0.86f, 0.42f, 1.0f});

    std::snprintf(lineBuf, sizeof(lineBuf), "RG PASS %u(-%u) BAT:%u ASYNC:%u", data.livePasses,
                  data.culledPasses, data.submissionBatches, data.asyncOverlapPasses);
    PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale + 3.0f * lineStep, scale,
                 lineBuf, {0.72f, 0.84f, 1.0f, 1.0f});

    std::snprintf(lineBuf, sizeof(lineBuf), "HIT CL:%llu DS:%llu RP:%llu",
                  static_cast<unsigned long long>(data.cmdPoolHits),
                  static_cast<unsigned long long>(data.descCacheHits),
                  static_cast<unsigned long long>(data.resPoolHits));
    PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale + 4.0f * lineStep, scale,
                 lineBuf, {0.82f, 0.78f, 0.96f, 1.0f});

    const char* shadowTag =
        data.rayTracedShadowsActive ? "RT" : (data.csmActive ? "CSM" : "--");
    const char* reflTag = data.rtReflectionsActive ? "RT" : (data.ssrActive ? "SS" : "--");
    if (data.giActive && data.localLightShadowsActive) {
        std::snprintf(lineBuf, sizeof(lineBuf), "FEAT SHD:%s+%u GI:ON RFL:%s FOG:%s", shadowTag,
                      data.activeLocalShadowLights, reflTag,
                      data.volumetricFogActive ? "ON" : "--");
    } else if (data.giActive) {
        std::snprintf(lineBuf, sizeof(lineBuf), "FEAT SHD:%s GI:ON RFL:%s FOG:%s", shadowTag,
                      reflTag, data.volumetricFogActive ? "ON" : "--");
    } else if (data.animationActive && data.volumetricFogActive) {
        std::snprintf(lineBuf, sizeof(lineBuf), "FEAT SHD:%s SSR:%s FOG:ON ANIM:%s", shadowTag,
                      data.ssrActive ? "ON" : "--", data.animationPaused ? "P" : "ON");
    } else if (data.animationActive) {
        std::snprintf(lineBuf, sizeof(lineBuf), "FEAT SHD:%s SSR:%s ANIM:%s(%u)", shadowTag,
                      data.ssrActive ? "ON" : "--", data.animationPaused ? "PAUS" : "PLAY",
                      data.animationBoneCount);
    } else if (data.volumetricFogActive) {
        std::snprintf(lineBuf, sizeof(lineBuf), "FEAT SHD:%s SSR:%s FOG:ON MV:%s", shadowTag,
                      data.ssrActive ? "ON" : "--", data.motionVectorsActive ? "ON" : "--");
    } else if (data.autoExposureActive) {
        std::snprintf(lineBuf, sizeof(lineBuf), "FEAT SHD:%s AO:%s SSR:%s AE:%.2f",
                      shadowTag, data.gtaoActive ? "ON" : "--",
                      data.ssrActive ? "ON" : "--", data.adaptedExposure);
    } else {
        std::snprintf(lineBuf, sizeof(lineBuf), "FEAT SHD:%s AO:%s SSR:%s CL:%u",
                      shadowTag, data.gtaoActive ? "ON" : "--",
                      data.ssrActive ? "ON" : "--", data.activeClusterLights);
    }
    PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale + 5.0f * lineStep, scale,
                 lineBuf, {0.42f, 0.96f, 0.88f, 1.0f});

    const char* viewLabel = data.debugViewLabel.empty() ? "FINAL" : data.debugViewLabel.c_str();
    const bool isDebugView = (data.debugViewLabel != "FINAL" && !data.debugViewLabel.empty());
    if (data.gpuProfilerValid) {
        std::snprintf(lineBuf, sizeof(lineBuf), "VIEW:%s | GPU:%.2fms", viewLabel,
                      data.totalGpuMs);
    } else {
        std::snprintf(lineBuf, sizeof(lineBuf), "VIEW:%s | GPU:--", viewLabel);
    }
    PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale + 6.0f * lineStep, scale,
                 lineBuf,
                 isDebugView ? RgbaColor{1.0f, 0.72f, 0.28f, 1.0f}
                             : RgbaColor{0.76f, 0.92f, 1.0f, 1.0f});

    const char* tmLabel = data.toneMapLabel.empty() ? "ACES" : data.toneMapLabel.c_str();
    const int scalePct = static_cast<int>(data.renderScale * 100.0f + 0.5f);
    std::snprintf(lineBuf, sizeof(lineBuf), "POST TM:%s RS:%d%% MB:%s DOF:%s", tmLabel, scalePct,
                  data.motionBlurActive ? "ON" : "--", data.dofActive ? "ON" : "--");
    PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale + 7.0f * lineStep, scale,
                 lineBuf, {0.96f, 0.78f, 0.92f, 1.0f});

    if (showM20Row) {
        const char* texTag =
            data.compressedTexLabel.empty() ? "RGBA8" : data.compressedTexLabel.c_str();
        const char* pipeTag = data.visBufferActive ? "VB" : "FWD";
        const char* skyTag = data.volumetricCloudsActive ? "ATMO+CLD"
                             : (data.atmosphereActive ? "ATMO" : "");
        const char* oceanTag =
            data.oceanActive
                ? (data.terrainActive ? (data.particlesActive ? " OCN+TER+PTCL" : " OCN+TER")
                                      : (data.particlesActive ? " OCEAN+PTCL" : " OCEAN"))
                : (data.terrainActive ? (data.particlesActive ? " TER+PTCL" : " TERRAIN")
                                      : (data.particlesActive ? " PTCL" : ""));
        if (data.lodActive) {
            std::snprintf(lineBuf, sizeof(lineBuf), "%s LOD %u/%u/%u | %s %.1fx%s", pipeTag,
                          data.gpuLod0Count, data.gpuLod1Count, data.gpuLod2Count, texTag,
                          data.textureCompressionRatio, oceanTag);
        } else if (skyTag[0] != '\0') {
            std::snprintf(lineBuf, sizeof(lineBuf), "%s SKY:%s%s | %s %.1fx", pipeTag, skyTag,
                          oceanTag, texTag, data.textureCompressionRatio);
        } else if (data.oceanActive) {
            std::snprintf(lineBuf, sizeof(lineBuf), "%s FFT-OCEAN | %s %.1fx", pipeTag, texTag,
                          data.textureCompressionRatio);
        } else if (data.visBufferActive) {
            std::snprintf(lineBuf, sizeof(lineBuf), "PIPE:VISBUF | %s %.1fx", texTag,
                          data.textureCompressionRatio);
        } else {
            std::snprintf(lineBuf, sizeof(lineBuf), "TEX %s (%.1fx VRAM SAVED)", texTag,
                          data.textureCompressionRatio);
        }
        PushUtf8Text(cpuVertices_, pad + 4.0f * scale, pad + 5.0f * scale + 8.0f * lineStep, scale,
                     lineBuf, {0.55f, 0.96f, 0.58f, 1.0f});
    }

    // 2. 右上角实时 GPU Profiler 面板（逐 Pass 耗时条形图 + 60 帧耗时波形）
    if (data.showGpuProfiler && fbWidth >= 480 && fbHeight >= 240) {
        const float profW =
            std::min<float>(static_cast<float>(fbWidth) - panelW - 3.0f * pad, 206.0f * scale);
        if (profW >= 120.0f * scale) {
            constexpr size_t kMaxShownPasses = 9;
            std::vector<HudGpuPassEntry> sortedPasses = data.gpuPasses;
            std::stable_sort(sortedPasses.begin(), sortedPasses.end(),
                             [](const HudGpuPassEntry& a, const HudGpuPassEntry& b) {
                                 return a.durationMs > b.durationMs;
                             });
            if (sortedPasses.size() > kMaxShownPasses) {
                sortedPasses.resize(kMaxShownPasses);
            }

            const float rowStep = 9.0f * scale;
            const float graphH = 26.0f * scale;
            const size_t shownRows = std::max<size_t>(1u, sortedPasses.size());
            const float profH = std::min<float>(
                static_cast<float>(fbHeight) - 2.0f * pad,
                16.0f * scale + static_cast<float>(shownRows) * rowStep + graphH + 10.0f * scale);
            const float profX = static_cast<float>(fbWidth) - pad - profW;
            const float profY = pad;

            PushSolidRect(cpuVertices_, profX, profY, profW, profH, {0.05f, 0.08f, 0.14f, 0.82f});
            PushSolidRect(cpuVertices_, profX, profY, profW, 2.0f * scale,
                          {0.98f, 0.68f, 0.24f, 0.95f});

            if (data.gpuProfilerValid) {
                std::snprintf(lineBuf, sizeof(lineBuf), "GPU PROF %.2fms (SPAN %.2f)",
                              data.totalGpuMs, data.spanGpuMs);
            } else {
                std::snprintf(lineBuf, sizeof(lineBuf), "GPU PROF (COLLECTING...)");
            }
            PushUtf8Text(cpuVertices_, profX + 4.0f * scale, profY + 5.0f * scale, scale, lineBuf,
                         {1.0f, 0.88f, 0.55f, 1.0f});

            const float denomMs = std::max(data.totalGpuMs, 0.05f);
            const float barMaxW = profW - 8.0f * scale;
            float rowY = profY + 15.0f * scale;
            if (sortedPasses.empty()) {
                PushUtf8Text(cpuVertices_, profX + 4.0f * scale, rowY, scale,
                             "NO GPU TIMESTAMPS YET", {0.70f, 0.76f, 0.84f, 1.0f});
                rowY += rowStep;
            } else {
                for (const auto& pe : sortedPasses) {
                    const float share = std::clamp(pe.durationMs / denomMs, 0.0f, 1.0f);
                    const RgbaColor barCol =
                        (share > 0.35f) ? RgbaColor{0.92f, 0.34f, 0.28f, 0.44f}
                                        : ((share > 0.15f) ? RgbaColor{0.96f, 0.72f, 0.24f, 0.40f}
                                                           : RgbaColor{0.20f, 0.78f, 0.58f, 0.36f});
                    PushSolidRect(cpuVertices_, profX + 4.0f * scale, rowY - 1.0f * scale,
                                  std::max(2.0f * scale, barMaxW * share), 8.0f * scale, barCol);

                    std::string shortName = pe.name;
                    if (shortName.size() > 19) shortName.resize(19);
                    std::snprintf(lineBuf, sizeof(lineBuf), "%c %-19s %5.2fms",
                                  pe.isAsyncCompute ? 'C' : 'G', shortName.c_str(), pe.durationMs);
                    const RgbaColor txtCol =
                        pe.isAsyncCompute ? RgbaColor{1.0f, 0.84f, 0.58f, 1.0f}
                                          : RgbaColor{0.88f, 0.95f, 1.0f, 1.0f};
                    PushUtf8Text(cpuVertices_, profX + 5.0f * scale, rowY, scale, lineBuf, txtCol);
                    rowY += rowStep;
                }
            }

            // 底部 60 帧耗时柱状波形（灰蓝=CPU, 青/绿/琥珀=GPU, 水平参考线=16.67ms）
            const float gx = profX + 4.0f * scale;
            const float gy = rowY + 3.0f * scale;
            const float gw = profW - 8.0f * scale;
            if (gy + graphH <= profY + profH - 2.0f * scale) {
                PushSolidRect(cpuVertices_, gx, gy, gw, graphH, {0.02f, 0.04f, 0.08f, 0.90f});

                float peakMs = 20.0f;
                for (float v : data.cpuFrameHistoryMs) peakMs = std::max(peakMs, v);
                for (float v : data.gpuFrameHistoryMs) peakMs = std::max(peakMs, v);
                peakMs = std::min(peakMs, 66.7f);

                // 16.67ms (60 FPS) 参考线
                const float refFrac = std::clamp(16.67f / peakMs, 0.0f, 1.0f);
                const float refY = gy + graphH * (1.0f - refFrac);
                PushSolidRect(cpuVertices_, gx, refY, gw, std::max(1.0f, 0.6f * scale),
                              {0.35f, 0.85f, 0.45f, 0.55f});

                const size_t nBars =
                    std::max(data.cpuFrameHistoryMs.size(), data.gpuFrameHistoryMs.size());
                if (nBars > 0) {
                    const float barW = std::max(1.0f, gw / static_cast<float>(std::max<size_t>(nBars, 32u)));
                    const float xStart = gx + gw - barW * static_cast<float>(nBars);
                    for (size_t i = 0; i < nBars; ++i) {
                        const float bx = xStart + static_cast<float>(i) * barW;
                        if (i < data.cpuFrameHistoryMs.size() && data.cpuFrameHistoryMs[i] > 0.01f) {
                            const float h =
                                graphH * std::clamp(data.cpuFrameHistoryMs[i] / peakMs, 0.02f, 1.0f);
                            PushSolidRect(cpuVertices_, bx, gy + graphH - h,
                                          std::max(1.0f, barW - 0.5f), h,
                                          {0.38f, 0.52f, 0.72f, 0.45f});
                        }
                        if (i < data.gpuFrameHistoryMs.size() && data.gpuFrameHistoryMs[i] > 0.001f) {
                            const float gv = data.gpuFrameHistoryMs[i];
                            const float h = graphH * std::clamp(gv / peakMs, 0.04f, 1.0f);
                            const RgbaColor gc =
                                (gv > 16.67f) ? RgbaColor{0.96f, 0.45f, 0.25f, 0.92f}
                                              : RgbaColor{0.22f, 0.92f, 0.82f, 0.90f};
                            PushSolidRect(cpuVertices_, bx, gy + graphH - h,
                                          std::max(1.0f, barW - 0.5f), h, gc);
                        }
                    }
                }
            }
        }
    }

    // 2. 自绘文本与 IME 组合串输入框（验证窗口文档 C-08 自绘 UI 融合）
    const float imeY = pad + panelH + 4.0f * scale;
    if (imeY + 18.0f * scale <= static_cast<float>(fbHeight)) {
        const RgbaColor boxBg =
            data.imeActive ? RgbaColor{0.08f, 0.16f, 0.24f, 0.88f}
                           : RgbaColor{0.06f, 0.08f, 0.12f, 0.72f};
        PushSolidRect(cpuVertices_, pad, imeY, panelW, 15.0f * scale, boxBg);

        float tx = PushUtf8Text(cpuVertices_, pad + 4.0f * scale, imeY + 4.0f * scale, scale,
                                data.imeActive ? "IME> " : "TXT> ",
                                {0.45f, 0.88f, 1.0f, 1.0f});
        if (!data.committedText.empty()) {
            tx = PushUtf8Text(cpuVertices_, tx, imeY + 4.0f * scale, scale,
                              data.committedText.c_str(), {0.95f, 0.95f, 0.95f, 1.0f});
        }
        if (data.imeActive && !data.imePreedit.empty()) {
            const float preStart = tx;
            const uint32_t curOff =
                std::min<uint32_t>(data.imeCursorOffset,
                                   static_cast<uint32_t>(data.imePreedit.size()));
            float cursorX = PushUtf8Text(cpuVertices_, tx, imeY + 4.0f * scale, scale,
                                         data.imePreedit.c_str(), {0.35f, 1.0f, 0.85f, 1.0f},
                                         curOff);
            tx = PushUtf8Text(cpuVertices_, cursorX, imeY + 4.0f * scale, scale,
                              data.imePreedit.c_str() + curOff, {0.35f, 1.0f, 0.85f, 1.0f});
            // 组合串下划线与输入光标竖线
            PushSolidRect(cpuVertices_, preStart, imeY + 12.0f * scale,
                          std::max(2.0f * scale, tx - preStart), 1.0f * scale,
                          {0.35f, 1.0f, 0.85f, 0.95f});
            PushSolidRect(cpuVertices_, cursorX, imeY + 3.0f * scale, 1.2f * scale,
                          9.0f * scale, {1.0f, 0.92f, 0.25f, 1.0f});
        }
    }
    }  // !data.suppressDefaultPanel

    if (!extraVertices.empty() && cpuVertices_.size() < kMaxHudVertices) {
        const size_t avail = kMaxHudVertices - cpuVertices_.size();
        const size_t take = std::min(avail, extraVertices.size());
        cpuVertices_.insert(cpuVertices_.end(), extraVertices.begin(),
                            extraVertices.begin() + static_cast<std::ptrdiff_t>(take));
    }

    lastVertexCount_ = static_cast<uint32_t>(cpuVertices_.size());
    if (lastVertexCount_ == 0) {
        return rhi::Result::Success();
    }

    rhi::BufferDesc vbDesc{};
    vbDesc.size = kPooledHudBufferBytes;
    vbDesc.usage = rhi::BufferUsage::Vertex;
    vbDesc.memory = rhi::MemoryType::Upload;
    vbDesc.debugName = "PooledDebugHudVB";
    rhi::Result r = resourcePool.AcquireBuffer(vbDesc, outPooledVb);
    if (!r.ok()) return r;

    void* mapped = nullptr;
    r = device_->MapBuffer(outPooledVb, &mapped);
    if (!r.ok()) return r;
    std::memcpy(mapped, cpuVertices_.data(), cpuVertices_.size() * sizeof(HudVertex));
    device_->UnmapBuffer(outPooledVb);
    return rhi::Result::Success();
}

rhi::Result DebugHudPass::RecordOverlay(rhi::CommandList& cmd,
                                        rhi::DescriptorCache& descriptorCache,
                                        rhi::Handle<rhi::TextureView> targetView,
                                        uint32_t fbWidth, uint32_t fbHeight,
                                        rhi::Handle<rhi::Buffer> vertexBuffer,
                                        rhi::Handle<rhi::Buffer> sdfStagingBuffer) {
    if (!device_ || !pipeline_.IsValid() || !targetView.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState, "DebugHudPass invalid state");
    }

    if (atlasNeedsInitialBarrier_ || sdfAtlasNeedsInitialBarrier_) {
        if (atlasNeedsInitialBarrier_ && fontAtlasTex_.IsValid()) {
            rhi::BarrierDesc preBd{};
            preBd.texture = fontAtlasTex_;
            preBd.range = {0, 1, 0, 1};
            preBd.before = rhi::ResourceState::Undefined;
            preBd.after = rhi::ResourceState::CopyDst;
            cmd.ResourceBarrier(preBd);
        }
        if (sdfAtlasNeedsInitialBarrier_ && sdfAtlasTex_.IsValid()) {
            rhi::BarrierDesc preSdf{};
            preSdf.texture = sdfAtlasTex_;
            preSdf.range = {0, 1, 0, 1};
            preSdf.before = rhi::ResourceState::Undefined;
            preSdf.after = rhi::ResourceState::CopyDst;
            cmd.ResourceBarrier(preSdf);
        }

        rhi::Result fr = device_->GetUploadManager()->Flush(cmd);
        if (!fr.ok()) return fr;
        if (atlasNeedsInitialBarrier_ && fontAtlasTex_.IsValid()) {
            rhi::BarrierDesc bd{};
            bd.texture = fontAtlasTex_;
            bd.range = {0, 1, 0, 1};
            bd.before = rhi::ResourceState::CopyDst;
            bd.after = rhi::ResourceState::ShaderRead;
            cmd.ResourceBarrier(bd);
            atlasNeedsInitialBarrier_ = false;
        }
        if (sdfAtlasNeedsInitialBarrier_ && sdfAtlasTex_.IsValid()) {
            rhi::BarrierDesc bd{};
            bd.texture = sdfAtlasTex_;
            bd.range = {0, 1, 0, 1};
            bd.before = rhi::ResourceState::CopyDst;
            bd.after = rhi::ResourceState::ShaderRead;
            cmd.ResourceBarrier(bd);
            sdfAtlasNeedsInitialBarrier_ = false;
            sdfTexInitialized_ = true;
        }
    }

    // E12：在 RenderPass 前执行零 WaitIdle 的动态 SDF 字形图集异步上传
    if (sdfUploadPending_ && sdfStagingBuffer.IsValid() && sdfAtlasTex_.IsValid() &&
        sdfAtlasW_ > 0 && sdfAtlasH_ > 0) {
        rhi::BarrierDesc preCopy{};
        preCopy.texture = sdfAtlasTex_;
        preCopy.range = {0, 1, 0, 1};
        preCopy.before =
            sdfTexInitialized_ ? rhi::ResourceState::ShaderRead : rhi::ResourceState::Undefined;
        preCopy.after = rhi::ResourceState::CopyDst;
        cmd.ResourceBarrier(preCopy);

        rhi::CopyBufferTextureDesc copyDesc{};
        copyDesc.buffer = sdfStagingBuffer;
        copyDesc.bufferOffset = 0;
        copyDesc.rowPitch = 0;
        copyDesc.slicePitch = 0;
        copyDesc.texture = sdfAtlasTex_;
        copyDesc.range = {0, 1, 0, 1};
        copyDesc.textureOffset = {0, 0, 0};
        copyDesc.aspect = rhi::TextureAspect::All;
        copyDesc.extent = {sdfAtlasW_, sdfAtlasH_, 1u};
        cmd.CopyBufferToTexture(copyDesc);

        rhi::BarrierDesc postCopy{};
        postCopy.texture = sdfAtlasTex_;
        postCopy.range = {0, 1, 0, 1};
        postCopy.before = rhi::ResourceState::CopyDst;
        postCopy.after = rhi::ResourceState::ShaderRead;
        cmd.ResourceBarrier(postCopy);

        sdfTexInitialized_ = true;
        sdfUploadPending_ = false;
    }

    if (lastVertexCount_ == 0 || !vertexBuffer.IsValid() || fbWidth == 0 || fbHeight == 0) {
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 4> bindItems{};
    bindItems[0].binding = 0;
    bindItems[0].textureView = fontAtlasView_;
    bindItems[1].binding = 1;
    bindItems[1].sampler = nearestSampler_;
    bindItems[2].binding = 2;
    bindItems[2].textureView = sdfAtlasView_;
    bindItems[3].binding = 3;
    bindItems[3].sampler = linearSampler_;
    rhi::Handle<rhi::BindingSet> bs{};
    rhi::StageSplitBindingHint hint{rhi::ShaderStageFlags::Fragment, 0, true};
    rhi::Result r =
        descriptorCache.AcquireStageSplitSet({bindingLayout_, bindItems, "DebugHudSdfBS"}, hint, bs);
    if (!r.ok()) return r;

    rhi::RenderPassAttachment colorAtt{};
    colorAtt.view = targetView;
    colorAtt.loadOp = rhi::LoadOp::Load;
    colorAtt.storeOp = rhi::StoreOp::Store;
    std::array<rhi::RenderPassAttachment, 1> colors{colorAtt};

    rhi::RenderPassDesc rp{};
    rp.colorAttachments = colors;
    rp.renderArea = {0, 0, fbWidth, fbHeight};
    rp.debugName = "DebugHudOverlay";

    const float pc[4] = {1.0f / static_cast<float>(fbWidth),
                         1.0f / static_cast<float>(fbHeight), 0.0f, 0.0f};

    cmd.BeginRenderPass(rp);
    cmd.SetPipeline(pipeline_);
    cmd.SetBindingSet(0, bs);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.SetVertexBuffer(0, vertexBuffer, 0);
    cmd.Draw(lastVertexCount_, 1, 0, 0);
    cmd.EndRenderPass();
    return rhi::Result::Success();
}

}  // namespace renderer::passes
