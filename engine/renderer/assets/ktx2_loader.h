#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "engine/rhi/core/rhi.h"

namespace renderer::assets {

enum class CompressedTextureMode : uint32_t {
    Auto = 0,     // 按设备硬件能力自动优先选择 ASTC 4x4 (移动端/Lavapipe) -> BC7 (桌面) -> RGBA8
    Astc4x4 = 1,  // ASTC 4x4 (8 bpp, 4.0x 压缩)
    Astc6x6 = 2,  // ASTC 6x6 (3.56 bpp, 9.0x 压缩)
    Astc8x8 = 3,  // ASTC 8x8 (2.0 bpp, 16.0x 压缩)
    Bc7 = 4,      // BC7 Mode 6 (8 bpp, 4.0x 压缩)
    None = 5,     // 禁用硬件压缩（保持未压缩 RGBA8）
};

inline const char* CompressedTextureModeName(CompressedTextureMode m) noexcept {
    switch (m) {
        case CompressedTextureMode::Auto: return "AUTO";
        case CompressedTextureMode::Astc4x4: return "ASTC4x4";
        case CompressedTextureMode::Astc6x6: return "ASTC6x6";
        case CompressedTextureMode::Astc8x8: return "ASTC8x8";
        case CompressedTextureMode::Bc7: return "BC7";
        case CompressedTextureMode::None: return "RGBA8";
    }
    return "AUTO";
}

inline const char* FormatShortName(rhi::Format fmt) noexcept {
    switch (fmt) {
        case rhi::Format::ASTC4x4Unorm: return "ASTC4x4";
        case rhi::Format::ASTC4x4UnormSrgb: return "ASTC4x4-sRGB";
        case rhi::Format::ASTC6x6Unorm: return "ASTC6x6";
        case rhi::Format::ASTC6x6UnormSrgb: return "ASTC6x6-sRGB";
        case rhi::Format::ASTC8x8Unorm: return "ASTC8x8";
        case rhi::Format::ASTC8x8UnormSrgb: return "ASTC8x8-sRGB";
        case rhi::Format::BC7Unorm: return "BC7";
        case rhi::Format::BC7UnormSrgb: return "BC7-sRGB";
        case rhi::Format::BC1Unorm: return "BC1";
        case rhi::Format::BC3Unorm: return "BC3";
        case rhi::Format::RGBA8UnormSrgb: return "RGBA8-sRGB";
        case rhi::Format::RGBA8Unorm: return "RGBA8";
        default: return "OTHER";
    }
}

struct Ktx2MipLevel {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> data;
};

struct LoadedKtx2Texture {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t vkFormat = 0;
    rhi::Format format = rhi::Format::Undefined;
    bool isCompressed = false;
    std::vector<Ktx2MipLevel> mipLevels;
};

// 根据设备硬件支持能力选择最优硬件压缩格式（自动降级至 RGBA8）
rhi::Format SelectBestCompressedFormat(const rhi::Device& device, CompressedTextureMode requested,
                                       bool isSrgb) noexcept;

// 计算指定格式/尺寸的块对齐字节数
size_t ComputeMipByteSize(rhi::Format fmt, uint32_t width, uint32_t height) noexcept;

// 将 RGBA8 像素缓冲原生编码为目标块压缩格式（ASTC 4x4/6x6/8x8 或 BC7 Mode 6）
[[nodiscard]] rhi::Result EncodeRgba8ToCompressed(std::span<const uint8_t> rgba8, uint32_t width,
                                                  uint32_t height, rhi::Format targetFormat,
                                                  std::vector<uint8_t>& outBlocks);

// 将 RGBA8（含完整 Mipmap 链）打包为标准 KTX2 v2 二进制容器（支持 ASTC 4x4/6x6/8x8、BC7 与 RGBA8）
[[nodiscard]] rhi::Result EncodeKtx2FromRgba8Mips(
    const std::vector<std::pair<rhi::Extent2D, std::vector<uint8_t>>>& rgbaMips,
    rhi::Format targetFormat, std::vector<uint8_t>& outKtx2Bytes);

// 零外部依赖 KTX2 v2 解析器（支持未压缩与 ZLIB 超压缩，自动映射至 rhi::Format）
[[nodiscard]] rhi::Result LoadKtx2FromMemory(std::span<const uint8_t> bytes,
                                             LoadedKtx2Texture& outTex);
[[nodiscard]] rhi::Result LoadKtx2FromFile(const std::string& filePath,
                                           LoadedKtx2Texture& outTex);

}  // namespace renderer::assets
