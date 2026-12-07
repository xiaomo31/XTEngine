#include "engine/renderer/assets/ktx2_loader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>

namespace renderer::assets {
namespace {

constexpr uint8_t kKtx2Identifier[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32,
                                       0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};

// 标准 Vulkan VkFormat 数值常量（遵循 T-01，绝不包含原生 vulkan 头文件）
constexpr uint32_t kVkFmtRgba8Unorm = 37u;
constexpr uint32_t kVkFmtRgba8Srgb = 43u;
constexpr uint32_t kVkFmtBc1RgbaUnorm = 133u;
constexpr uint32_t kVkFmtBc3Unorm = 137u;
constexpr uint32_t kVkFmtBc7Unorm = 145u;
constexpr uint32_t kVkFmtBc7Srgb = 146u;
constexpr uint32_t kVkFmtAstc4x4Unorm = 157u;
constexpr uint32_t kVkFmtAstc4x4Srgb = 158u;
constexpr uint32_t kVkFmtAstc6x6Unorm = 165u;
constexpr uint32_t kVkFmtAstc6x6Srgb = 166u;
constexpr uint32_t kVkFmtAstc8x8Unorm = 171u;
constexpr uint32_t kVkFmtAstc8x8Srgb = 172u;

uint32_t ReadU32Le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadU64Le(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(ReadU32Le(p)) |
           (static_cast<uint64_t>(ReadU32Le(p + 4)) << 32);
}

void WriteU32Le(std::vector<uint8_t>& dst, uint32_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void WriteU64Le(std::vector<uint8_t>& dst, uint64_t v) {
    WriteU32Le(dst, static_cast<uint32_t>(v & 0xFFFFFFFFull));
    WriteU32Le(dst, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFull));
}

rhi::Format Ktx2FormatCodeToRhi(uint32_t fmtCode) noexcept {
    switch (fmtCode) {
        case kVkFmtRgba8Unorm: return rhi::Format::RGBA8Unorm;
        case kVkFmtRgba8Srgb: return rhi::Format::RGBA8UnormSrgb;
        case kVkFmtBc1RgbaUnorm: return rhi::Format::BC1Unorm;
        case kVkFmtBc3Unorm: return rhi::Format::BC3Unorm;
        case kVkFmtBc7Unorm: return rhi::Format::BC7Unorm;
        case kVkFmtBc7Srgb: return rhi::Format::BC7UnormSrgb;
        case kVkFmtAstc4x4Unorm: return rhi::Format::ASTC4x4Unorm;
        case kVkFmtAstc4x4Srgb: return rhi::Format::ASTC4x4UnormSrgb;
        case kVkFmtAstc6x6Unorm: return rhi::Format::ASTC6x6Unorm;
        case kVkFmtAstc6x6Srgb: return rhi::Format::ASTC6x6UnormSrgb;
        case kVkFmtAstc8x8Unorm: return rhi::Format::ASTC8x8Unorm;
        case kVkFmtAstc8x8Srgb: return rhi::Format::ASTC8x8UnormSrgb;
        default: return rhi::Format::Undefined;
    }
}

uint32_t RhiFormatToVkCode(rhi::Format fmt) noexcept {
    switch (fmt) {
        case rhi::Format::RGBA8Unorm: return kVkFmtRgba8Unorm;
        case rhi::Format::RGBA8UnormSrgb: return kVkFmtRgba8Srgb;
        case rhi::Format::BC1Unorm: return kVkFmtBc1RgbaUnorm;
        case rhi::Format::BC3Unorm: return kVkFmtBc3Unorm;
        case rhi::Format::BC7Unorm: return kVkFmtBc7Unorm;
        case rhi::Format::BC7UnormSrgb: return kVkFmtBc7Srgb;
        case rhi::Format::ASTC4x4Unorm: return kVkFmtAstc4x4Unorm;
        case rhi::Format::ASTC4x4UnormSrgb: return kVkFmtAstc4x4Srgb;
        case rhi::Format::ASTC6x6Unorm: return kVkFmtAstc6x6Unorm;
        case rhi::Format::ASTC6x6UnormSrgb: return kVkFmtAstc6x6Srgb;
        case rhi::Format::ASTC8x8Unorm: return kVkFmtAstc8x8Unorm;
        case rhi::Format::ASTC8x8UnormSrgb: return kVkFmtAstc8x8Srgb;
        default: return 0u;
    }
}

struct BitWriter128 {
    uint64_t lo = 0;
    uint64_t hi = 0;

    void SetBit(uint32_t pos, uint32_t bit) noexcept {
        if (bit == 0) return;
        if (pos < 64u) {
            lo |= (1ull << pos);
        } else if (pos < 128u) {
            hi |= (1ull << (pos - 64u));
        }
    }

    void WriteBits(uint32_t pos, uint32_t count, uint32_t value) noexcept {
        for (uint32_t i = 0; i < count; ++i) {
            SetBit(pos + i, (value >> i) & 1u);
        }
    }

    void StoreTo(uint8_t dst[16]) const noexcept {
        for (int i = 0; i < 8; ++i) dst[i] = static_cast<uint8_t>((lo >> (i * 8)) & 0xFFu);
        for (int i = 0; i < 8; ++i) dst[8 + i] = static_cast<uint8_t>((hi >> (i * 8)) & 0xFFu);
    }
};

// 从像素块（任意 bw x bh，边界自动 Clamp）计算主轴双端点 (e0, e1) 与每像素 [0, 1] 投影权重
void ComputeBlockEndpoints(const uint8_t* rgba8, uint32_t imgW, uint32_t imgH, uint32_t bx0,
                           uint32_t by0, uint32_t bw, uint32_t bh, uint8_t e0[4], uint8_t e1[4],
                           bool& outIsSolid, bool& outIsOpaque) noexcept {
    uint8_t minC[4] = {255, 255, 255, 255};
    uint8_t maxC[4] = {0, 0, 0, 0};
    double sum[4] = {0, 0, 0, 0};
    const uint32_t count = bw * bh;

    for (uint32_t dy = 0; dy < bh; ++dy) {
        const uint32_t py = std::min(by0 + dy, imgH - 1u);
        for (uint32_t dx = 0; dx < bw; ++dx) {
            const uint32_t px = std::min(bx0 + dx, imgW - 1u);
            const uint8_t* p = rgba8 + (static_cast<size_t>(py) * imgW + px) * 4u;
            for (int c = 0; c < 4; ++c) {
                minC[c] = std::min(minC[c], p[c]);
                maxC[c] = std::max(maxC[c], p[c]);
                sum[c] += static_cast<double>(p[c]);
            }
        }
    }

    outIsOpaque = (minC[3] == 255);
    const uint32_t maxSpan = std::max({uint32_t(maxC[0] - minC[0]), uint32_t(maxC[1] - minC[1]),
                                       uint32_t(maxC[2] - minC[2]), uint32_t(maxC[3] - minC[3])});
    if (maxSpan <= 1u) {
        outIsSolid = true;
        for (int c = 0; c < 4; ++c) {
            e0[c] = e1[c] = static_cast<uint8_t>(std::lround(sum[c] / count));
        }
        return;
    }

    outIsSolid = false;
    // 用最小/最大亮度像素作为抗噪声主轴端点（保留精确色相与对比度）
    float minLum = 1e9f;
    float maxLum = -1e9f;
    for (uint32_t dy = 0; dy < bh; ++dy) {
        const uint32_t py = std::min(by0 + dy, imgH - 1u);
        for (uint32_t dx = 0; dx < bw; ++dx) {
            const uint32_t px = std::min(bx0 + dx, imgW - 1u);
            const uint8_t* p = rgba8 + (static_cast<size_t>(py) * imgW + px) * 4u;
            const float lum =
                0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2] + 0.25f * p[3];
            if (lum < minLum) {
                minLum = lum;
                for (int c = 0; c < 4; ++c) e0[c] = p[c];
            }
            if (lum > maxLum) {
                maxLum = lum;
                for (int c = 0; c < 4; ++c) e1[c] = p[c];
            }
        }
    }
    if (e0[0] == e1[0] && e0[1] == e1[1] && e0[2] == e1[2] && e0[3] == e1[3]) {
        for (int c = 0; c < 4; ++c) {
            e0[c] = minC[c];
            e1[c] = maxC[c];
        }
    }
}

float ProjectPixelOntoEndpoints(const uint8_t p[4], const uint8_t e0[4],
                                const uint8_t e1[4]) noexcept {
    const float d0 = float(e1[0]) - float(e0[0]);
    const float d1 = float(e1[1]) - float(e0[1]);
    const float d2 = float(e1[2]) - float(e0[2]);
    const float d3 = float(e1[3]) - float(e0[3]);
    const float denom = d0 * d0 + d1 * d1 + d2 * d2 + d3 * d3;
    if (denom < 1e-4f) return 0.0f;
    const float num = (float(p[0]) - float(e0[0])) * d0 + (float(p[1]) - float(e0[1])) * d1 +
                      (float(p[2]) - float(e0[2])) * d2 + (float(p[3]) - float(e0[3])) * d3;
    return std::clamp(num / denom, 0.0f, 1.0f);
}

// ============================================================================
// BC7 Mode 6 块编码器（128 bits = 16 bytes，4x4 块，7-bit RGBA + P-bit + 4-bit 索引）
// ============================================================================
void EncodeBc7Mode6Block(const uint8_t* rgba8, uint32_t imgW, uint32_t imgH, uint32_t bx0,
                         uint32_t by0, uint8_t outBlock[16]) noexcept {
    uint8_t e0[4]{}, e1[4]{};
    bool isSolid = false;
    bool isOpaque = true;
    ComputeBlockEndpoints(rgba8, imgW, imgH, bx0, by0, 4u, 4u, e0, e1, isSolid, isOpaque);

    uint8_t idx[16]{};
    if (!isSolid) {
        for (uint32_t dy = 0; dy < 4u; ++dy) {
            const uint32_t py = std::min(by0 + dy, imgH - 1u);
            for (uint32_t dx = 0; dx < 4u; ++dx) {
                const uint32_t px = std::min(bx0 + dx, imgW - 1u);
                const uint8_t* p = rgba8 + (static_cast<size_t>(py) * imgW + px) * 4u;
                const float t = ProjectPixelOntoEndpoints(p, e0, e1);
                idx[dy * 4u + dx] = static_cast<uint8_t>(std::clamp(int(std::lround(t * 15.0f)), 0, 15));
            }
        }
    }

    // BC7 Mode 6 锚点规则：texel 0 的索引 MSB 必须为 0（<= 7）；否则翻转双端点与全部索引
    if (idx[0] >= 8u) {
        for (int c = 0; c < 4; ++c) std::swap(e0[c], e1[c]);
        for (int i = 0; i < 16; ++i) idx[i] = static_cast<uint8_t>(15u - idx[i]);
    }

    const uint32_t p0 = (((e0[0] & 1u) + (e0[1] & 1u) + (e0[2] & 1u)) >= 2u) ? 1u : 0u;
    const uint32_t p1 = (((e1[0] & 1u) + (e1[1] & 1u) + (e1[2] & 1u)) >= 2u) ? 1u : 0u;

    BitWriter128 bw{};
    bw.WriteBits(0u, 7u, 0x40u);  // Mode 6: 0000001 (bit 6 = 1)
    bw.WriteBits(7u, 7u, e0[0] >> 1);
    bw.WriteBits(14u, 7u, e1[0] >> 1);
    bw.WriteBits(21u, 7u, e0[1] >> 1);
    bw.WriteBits(28u, 7u, e1[1] >> 1);
    bw.WriteBits(35u, 7u, e0[2] >> 1);
    bw.WriteBits(42u, 7u, e1[2] >> 1);
    bw.WriteBits(49u, 7u, e0[3] >> 1);
    bw.WriteBits(56u, 7u, e1[3] >> 1);
    bw.SetBit(63u, p0);
    bw.SetBit(64u, p1);
    bw.WriteBits(65u, 3u, idx[0] & 0x7u);
    for (uint32_t i = 1; i < 16u; ++i) {
        bw.WriteBits(68u + (i - 1u) * 4u, 4u, idx[i] & 0xFu);
    }
    bw.StoreTo(outBlock);
}

// ============================================================================
// ASTC 1.0 块编码器（支持 4x4 / 6x6 / 8x8，Void-Extent 常量块 + 4x4 权重网格双端点块）
// ============================================================================
void EncodeAstcVoidExtentBlock(const uint8_t c[4], uint8_t outBlock[16]) noexcept {
    BitWriter128 bw{};
    // Khronos ASTC 1.0 Table C.2.10: LDR Void-Extent 常量色块（不带子坐标范围）
    bw.lo = 0xFFFFFFFFFFFFFDFCull;
    const uint64_t r16 = static_cast<uint64_t>(c[0]) * 257ull;
    const uint64_t g16 = static_cast<uint64_t>(c[1]) * 257ull;
    const uint64_t b16 = static_cast<uint64_t>(c[2]) * 257ull;
    const uint64_t a16 = static_cast<uint64_t>(c[3]) * 257ull;
    bw.hi = r16 | (g16 << 16) | (b16 << 32) | (a16 << 48);
    bw.StoreTo(outBlock);
}

void EncodeAstcBlock(const uint8_t* rgba8, uint32_t imgW, uint32_t imgH, uint32_t bx0, uint32_t by0,
                     uint32_t blockW, uint32_t blockH, uint8_t outBlock[16]) noexcept {
    uint8_t e0[4]{}, e1[4]{};
    bool isSolid = false;
    bool isOpaque = true;
    ComputeBlockEndpoints(rgba8, imgW, imgH, bx0, by0, blockW, blockH, e0, e1, isSolid, isOpaque);

    if (isSolid) {
        EncodeAstcVoidExtentBlock(e0, outBlock);
        return;
    }

    // 使用 4x4 权重网格（ASTC 硬件自动将其双线性插值至 4x4 / 6x6 / 8x8 任意块尺寸）：
    // - 不透明块：CEM=8 (LDR RGB Direct, 6 字节端点 = 48 bits) + R=7 (3-bit 权重, 16x3 = 48 bits)
    //   -> 总计 11 + 2 + 4 + 48 + 48 = 113 <= 128 bits，8 级细腻渐变！
    // - 含透明通道块：CEM=12 (LDR RGBA Direct, 8 字节端点 = 64 bits) + R=4 (2-bit 权重, 16x2 = 32 bits)
    //   -> 总计 11 + 2 + 4 + 64 + 32 = 113 <= 128 bits，完整 RGBA 精确双端点！
    // Khronos ASTC Table C.2.8 Row 0: [10:D=0][9:H=0][8:7:B=0 (W=4)][6:5:A=2 (H=4)][4:R0][3:2:00][1:R2][0:R1]
    const bool useRgb3Bit = isOpaque;
    const uint32_t blockMode = useRgb3Bit ? 0x053u : 0x042u;
    const uint32_t cem = useRgb3Bit ? 8u : 12u;
    const uint32_t weightBits = useRgb3Bit ? 3u : 2u;
    const uint32_t weightMax = (1u << weightBits) - 1u;

    BitWriter128 bw{};
    bw.WriteBits(0u, 11u, blockMode);
    bw.WriteBits(11u, 2u, 0u);     // 1 partition
    bw.WriteBits(13u, 4u, cem);    // CEM=8 (RGB direct) or CEM=12 (RGBA direct)

    // 端点字节（可用位数 >= 64 -> ASTC 自动采用无压缩 8-bit 整型编码，直接按序写入）
    bw.WriteBits(17u, 8u, e0[0]);
    bw.WriteBits(25u, 8u, e1[0]);
    bw.WriteBits(33u, 8u, e0[1]);
    bw.WriteBits(41u, 8u, e1[1]);
    bw.WriteBits(49u, 8u, e0[2]);
    bw.WriteBits(57u, 8u, e1[2]);
    if (!useRgb3Bit) {
        bw.WriteBits(65u, 8u, e0[3]);
        bw.WriteBits(73u, 8u, e1[3]);
    }

    // 采样 4x4 权重网格（对应 ASTC 硬件插值中心点）并按 ASTC 规范自 bit 127 向低位反序写入
    uint32_t streamBitPos = 0u;
    for (uint32_t gy = 0; gy < 4u; ++gy) {
        const uint32_t dy = (blockH <= 4u)
                                ? gy
                                : std::min(blockH - 1u, (gy * (blockH - 1u) + 1u) / 3u);
        const uint32_t py = std::min(by0 + dy, imgH - 1u);
        for (uint32_t gx = 0; gx < 4u; ++gx) {
            const uint32_t dx = (blockW <= 4u)
                                    ? gx
                                    : std::min(blockW - 1u, (gx * (blockW - 1u) + 1u) / 3u);
            const uint32_t px = std::min(bx0 + dx, imgW - 1u);
            const uint8_t* p = rgba8 + (static_cast<size_t>(py) * imgW + px) * 4u;
            const float t = ProjectPixelOntoEndpoints(p, e0, e1);
            const uint32_t q = static_cast<uint32_t>(
                std::clamp(int(std::lround(t * float(weightMax))), 0, int(weightMax)));
            for (uint32_t b = 0; b < weightBits; ++b) {
                const uint32_t bit = (q >> b) & 1u;
                bw.SetBit(127u - streamBitPos, bit);
                ++streamBitPos;
            }
        }
    }
    bw.StoreTo(outBlock);
}

bool SupportsSampledUpload(const rhi::Device& dev, rhi::Format fmt) noexcept {
    const auto sup = dev.QueryFormatSupport(fmt);
    return rhi::Has(sup, rhi::FormatSupport::Sampled | rhi::FormatSupport::CopyDst);
}

}  // namespace

rhi::Format SelectBestCompressedFormat(const rhi::Device& device, CompressedTextureMode requested,
                                       bool isSrgb) noexcept {
    const rhi::Format fallback = isSrgb ? rhi::Format::RGBA8UnormSrgb : rhi::Format::RGBA8Unorm;
    if (requested == CompressedTextureMode::None) {
        return fallback;
    }

    auto tryFmt = [&](rhi::Format srgbFmt, rhi::Format linFmt) -> rhi::Format {
        rhi::Format chosen = isSrgb ? srgbFmt : linFmt;
        if (SupportsSampledUpload(device, chosen)) return chosen;
        if (isSrgb && SupportsSampledUpload(device, linFmt)) return linFmt;
        return rhi::Format::Undefined;
    };

    if (requested == CompressedTextureMode::Astc4x4) {
        rhi::Format f = tryFmt(rhi::Format::ASTC4x4UnormSrgb, rhi::Format::ASTC4x4Unorm);
        return (f != rhi::Format::Undefined) ? f : fallback;
    }
    if (requested == CompressedTextureMode::Astc6x6) {
        rhi::Format f = tryFmt(rhi::Format::ASTC6x6UnormSrgb, rhi::Format::ASTC6x6Unorm);
        return (f != rhi::Format::Undefined) ? f : fallback;
    }
    if (requested == CompressedTextureMode::Astc8x8) {
        rhi::Format f = tryFmt(rhi::Format::ASTC8x8UnormSrgb, rhi::Format::ASTC8x8Unorm);
        return (f != rhi::Format::Undefined) ? f : fallback;
    }
    if (requested == CompressedTextureMode::Bc7) {
        rhi::Format f = tryFmt(rhi::Format::BC7UnormSrgb, rhi::Format::BC7Unorm);
        return (f != rhi::Format::Undefined) ? f : fallback;
    }

    // Auto 策略：优先 ASTC 4x4（移动端 Adreno 840 原生硬件加速 + Lavapipe 支持）-> BC7 -> RGBA8
    if (rhi::Format f = tryFmt(rhi::Format::ASTC4x4UnormSrgb, rhi::Format::ASTC4x4Unorm);
        f != rhi::Format::Undefined) {
        return f;
    }
    if (rhi::Format f = tryFmt(rhi::Format::BC7UnormSrgb, rhi::Format::BC7Unorm);
        f != rhi::Format::Undefined) {
        return f;
    }
    return fallback;
}

size_t ComputeMipByteSize(rhi::Format fmt, uint32_t width, uint32_t height) noexcept {
    const rhi::FormatInfo fi = rhi::GetStaticFormatInfo(fmt, rhi::TextureAspect::All);
    if (fi.bytesPerBlock == 0 || width == 0 || height == 0) return 0;
    const size_t bx = (width + fi.blockExtent.width - 1u) / fi.blockExtent.width;
    const size_t by = (height + fi.blockExtent.height - 1u) / fi.blockExtent.height;
    return bx * by * fi.bytesPerBlock;
}

rhi::Result EncodeRgba8ToCompressed(std::span<const uint8_t> rgba8, uint32_t width, uint32_t height,
                                    rhi::Format targetFormat, std::vector<uint8_t>& outBlocks) {
    if (width == 0 || height == 0 || rgba8.size() < static_cast<size_t>(width) * height * 4u) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "EncodeRgba8ToCompressed invalid input RGBA8 dimensions");
    }

    if (targetFormat == rhi::Format::RGBA8Unorm || targetFormat == rhi::Format::RGBA8UnormSrgb) {
        const size_t n = static_cast<size_t>(width) * height * 4u;
        outBlocks.assign(rgba8.data(), rgba8.data() + n);
        return rhi::Result::Success();
    }

    const rhi::FormatInfo fi = rhi::GetStaticFormatInfo(targetFormat, rhi::TextureAspect::All);
    if (!fi.compressed || fi.bytesPerBlock != 16u) {
        return rhi::Result::Failure(rhi::ErrorCode::Unsupported,
                                    "Unsupported target block compression format");
    }

    const uint32_t bw = fi.blockExtent.width;
    const uint32_t bh = fi.blockExtent.height;
    const uint32_t blocksX = (width + bw - 1u) / bw;
    const uint32_t blocksY = (height + bh - 1u) / bh;
    outBlocks.resize(static_cast<size_t>(blocksX) * blocksY * 16u);

    const bool isBc7 =
        (targetFormat == rhi::Format::BC7Unorm || targetFormat == rhi::Format::BC7UnormSrgb);
    const bool isAstc = (targetFormat == rhi::Format::ASTC4x4Unorm ||
                         targetFormat == rhi::Format::ASTC4x4UnormSrgb ||
                         targetFormat == rhi::Format::ASTC6x6Unorm ||
                         targetFormat == rhi::Format::ASTC6x6UnormSrgb ||
                         targetFormat == rhi::Format::ASTC8x8Unorm ||
                         targetFormat == rhi::Format::ASTC8x8UnormSrgb);
    if (!isBc7 && !isAstc) {
        return rhi::Result::Failure(rhi::ErrorCode::Unsupported,
                                    "Encoder only supports ASTC 4x4/6x6/8x8 and BC7");
    }

    for (uint32_t by = 0; by < blocksY; ++by) {
        for (uint32_t bx = 0; bx < blocksX; ++bx) {
            uint8_t* dst = outBlocks.data() + (static_cast<size_t>(by) * blocksX + bx) * 16u;
            if (isBc7) {
                EncodeBc7Mode6Block(rgba8.data(), width, height, bx * 4u, by * 4u, dst);
            } else {
                EncodeAstcBlock(rgba8.data(), width, height, bx * bw, by * bh, bw, bh, dst);
            }
        }
    }
    return rhi::Result::Success();
}

rhi::Result EncodeKtx2FromRgba8Mips(
    const std::vector<std::pair<rhi::Extent2D, std::vector<uint8_t>>>& rgbaMips,
    rhi::Format targetFormat, std::vector<uint8_t>& outKtx2Bytes) {
    if (rgbaMips.empty() || rgbaMips[0].first.width == 0 || rgbaMips[0].first.height == 0) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "Empty mip list for KTX2");
    }
    const uint32_t vkFmt = RhiFormatToVkCode(targetFormat);
    if (vkFmt == 0u) {
        return rhi::Result::Failure(rhi::ErrorCode::Unsupported, "Unsupported KTX2 target format");
    }

    std::vector<std::vector<uint8_t>> encodedLevels(rgbaMips.size());
    for (size_t i = 0; i < rgbaMips.size(); ++i) {
        rhi::Result r = EncodeRgba8ToCompressed(rgbaMips[i].second, rgbaMips[i].first.width,
                                                rgbaMips[i].first.height, targetFormat,
                                                encodedLevels[i]);
        if (!r.ok()) return r;
    }

    const uint32_t levelCount = static_cast<uint32_t>(encodedLevels.size());
    const uint64_t headerAndIndexBytes = 80ull + static_cast<uint64_t>(levelCount) * 24ull;
    // 对齐至 16 字节以符合 KTX2 块纹理偏移要求
    uint64_t dataStart = (headerAndIndexBytes + 15ull) & ~15ull;

    std::vector<uint64_t> offsets(levelCount, 0);
    uint64_t cursor = dataStart;
    // KTX2 规范要求数据按小 mip -> 大 mip 或顺序排列均可（Level Index 精确描述每级偏移）
    for (uint32_t i = 0; i < levelCount; ++i) {
        cursor = (cursor + 15ull) & ~15ull;
        offsets[i] = cursor;
        cursor += encodedLevels[i].size();
    }

    outKtx2Bytes.clear();
    outKtx2Bytes.reserve(static_cast<size_t>(cursor));

    // 1. 80-byte KTX2 Header
    outKtx2Bytes.insert(outKtx2Bytes.end(), std::begin(kKtx2Identifier), std::end(kKtx2Identifier));
    WriteU32Le(outKtx2Bytes, vkFmt);                   // vkFormat
    WriteU32Le(outKtx2Bytes, 1u);                      // typeSize
    WriteU32Le(outKtx2Bytes, rgbaMips[0].first.width); // pixelWidth
    WriteU32Le(outKtx2Bytes, rgbaMips[0].first.height);// pixelHeight
    WriteU32Le(outKtx2Bytes, 0u);                      // pixelDepth (2D)
    WriteU32Le(outKtx2Bytes, 0u);                      // layerCount (non-array)
    WriteU32Le(outKtx2Bytes, 1u);                      // faceCount
    WriteU32Le(outKtx2Bytes, levelCount);              // levelCount
    WriteU32Le(outKtx2Bytes, 0u);                      // supercompressionScheme (None)
    WriteU32Le(outKtx2Bytes, 0u);                      // dfdByteOffset
    WriteU32Le(outKtx2Bytes, 0u);                      // dfdByteLength
    WriteU32Le(outKtx2Bytes, 0u);                      // kvdByteOffset
    WriteU32Le(outKtx2Bytes, 0u);                      // kvdByteLength
    WriteU64Le(outKtx2Bytes, 0ull);                    // sgdByteOffset
    WriteU64Le(outKtx2Bytes, 0ull);                    // sgdByteLength

    // 2. Level Index (24 bytes per mip)
    for (uint32_t i = 0; i < levelCount; ++i) {
        WriteU64Le(outKtx2Bytes, offsets[i]);
        WriteU64Le(outKtx2Bytes, encodedLevels[i].size());
        WriteU64Le(outKtx2Bytes, encodedLevels[i].size());
    }

    // 3. Level Payloads
    for (uint32_t i = 0; i < levelCount; ++i) {
        while (outKtx2Bytes.size() < offsets[i]) outKtx2Bytes.push_back(0u);
        outKtx2Bytes.insert(outKtx2Bytes.end(), encodedLevels[i].begin(), encodedLevels[i].end());
    }
    return rhi::Result::Success();
}

rhi::Result LoadKtx2FromMemory(std::span<const uint8_t> bytes, LoadedKtx2Texture& outTex) {
    outTex = {};
    if (bytes.size() < 80u) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "KTX2 buffer too small");
    }
    if (std::memcmp(bytes.data(), kKtx2Identifier, sizeof(kKtx2Identifier)) != 0) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "Invalid KTX2 magic header");
    }

    const uint32_t vkFmt = ReadU32Le(bytes.data() + 12);
    const uint32_t pixelW = ReadU32Le(bytes.data() + 20);
    const uint32_t pixelH = ReadU32Le(bytes.data() + 24);
    const uint32_t levelCount = std::max(1u, ReadU32Le(bytes.data() + 40));
    const uint32_t supercomp = ReadU32Le(bytes.data() + 44);

    if (supercomp != 0u) {
        return rhi::Result::Failure(rhi::ErrorCode::Unsupported,
                                    "KTX2 supercompression scheme unsupported (only None=0)");
    }
    const rhi::Format fmt = Ktx2FormatCodeToRhi(vkFmt);
    if (fmt == rhi::Format::Undefined || pixelW == 0 || pixelH == 0) {
        return rhi::Result::Failure(rhi::ErrorCode::Unsupported,
                                    "Unsupported KTX2 format code or zero dimensions");
    }
    const size_t indexEnd = 80u + static_cast<size_t>(levelCount) * 24u;
    if (bytes.size() < indexEnd) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument, "Truncated KTX2 level index");
    }

    outTex.width = pixelW;
    outTex.height = pixelH;
    outTex.vkFormat = vkFmt;
    outTex.format = fmt;
    outTex.isCompressed = rhi::GetStaticFormatInfo(fmt, rhi::TextureAspect::All).compressed;
    outTex.mipLevels.resize(levelCount);

    for (uint32_t i = 0; i < levelCount; ++i) {
        const uint8_t* entry = bytes.data() + 80u + static_cast<size_t>(i) * 24u;
        const uint64_t byteOff = ReadU64Le(entry);
        const uint64_t byteLen = ReadU64Le(entry + 8);
        if (byteOff + byteLen > bytes.size()) {
            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                        "KTX2 mip payload out of bounds");
        }
        const uint32_t mw = std::max(1u, pixelW >> i);
        const uint32_t mh = std::max(1u, pixelH >> i);
        const size_t expected = ComputeMipByteSize(fmt, mw, mh);
        if (byteLen < expected) {
            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                        "KTX2 mip payload shorter than format block size");
        }
        outTex.mipLevels[i].width = mw;
        outTex.mipLevels[i].height = mh;
        outTex.mipLevels[i].data.assign(bytes.data() + byteOff, bytes.data() + byteOff + byteLen);
    }
    return rhi::Result::Success();
}

rhi::Result LoadKtx2FromFile(const std::string& filePath, LoadedKtx2Texture& outTex) {
    std::ifstream ifs(filePath, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "Failed to open KTX2 file: " + filePath);
    }
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(ifs)),
                             std::istreambuf_iterator<char>());
    return LoadKtx2FromMemory(raw, outTex);
}

}  // namespace renderer::assets
