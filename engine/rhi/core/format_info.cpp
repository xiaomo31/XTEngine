#include "engine/rhi/core/format_info.h"

namespace rhi {

bool IsPowerOfTwo(uint32_t v) {
    return v != 0 && (v & (v - 1)) == 0;
}

uint32_t SampleCountToBit(uint32_t sampleCount) {
    if (!IsPowerOfTwo(sampleCount)) return 0;
    // bit0=1x, bit1=2x, bit2=4x, bit3=8x, ...
    uint32_t bit = 0;
    while (sampleCount > 1) {
        sampleCount >>= 1;
        ++bit;
    }
    if (bit >= 32) return 0;
    return 1u << bit;
}

FormatInfo GetStaticFormatInfo(Format format, TextureAspect aspect) {
    FormatInfo info{};
    switch (format) {
        case Format::Undefined:
            return info;

        // 8-bit
        case Format::R8Unorm:
        case Format::R8Snorm:
        case Format::R8Uint:
        case Format::R8Sint:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 1;
            return info;

        // 16-bit
        case Format::R16Unorm:
        case Format::R16Float:
        case Format::R16Uint:
        case Format::R16Sint:
        case Format::RG8Unorm:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 2;
            return info;

        // 32-bit
        case Format::R32Float:
        case Format::R32Uint:
        case Format::R32Sint:
        case Format::RG16Float:
        case Format::RGBA8Unorm:
        case Format::RGBA8Uint:
        case Format::RGBA8Sint:
        case Format::BGRA8Unorm:
        case Format::R11G11B10Float:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 4;
            return info;

        case Format::RGBA8UnormSrgb:
        case Format::BGRA8UnormSrgb:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 4;
            info.srgb = true;
            return info;

        // 64-bit
        case Format::RG32Float:
        case Format::RG32Uint:
        case Format::RGBA16Float:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 8;
            return info;

        // 96-bit (vertex-only typically)
        case Format::RGB32Float:
        case Format::RGB32Uint:
        case Format::RGB32Sint:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 12;
            return info;

        // 128-bit
        case Format::RGBA32Float:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 16;
            return info;

        // 深度 / 模板格式（附录 D 规则 2）
        case Format::D16Unorm:
            if (aspect == TextureAspect::StencilOnly) return info;
            info.bytesPerBlock = 2;
            info.depth = true;
            return info;

        case Format::D32Float:
            if (aspect == TextureAspect::StencilOnly) return info;
            info.bytesPerBlock = 4;
            info.depth = true;
            return info;

        case Format::D24UnormS8Uint:
        case Format::D32FloatS8Uint:
            info.depth = true;
            info.stencil = true;
            if (aspect == TextureAspect::All) {
                info.bytesPerBlock = 0;  // 组合格式传 All 时 bytesPerBlock == 0
            } else if (aspect == TextureAspect::DepthOnly) {
                info.bytesPerBlock = 4;
            } else if (aspect == TextureAspect::StencilOnly) {
                info.bytesPerBlock = 1;
            }
            return info;

        // 压缩格式（4x4, 8B/block）
        case Format::BC1Unorm:
        case Format::BC4Unorm:
        case Format::ETC2RGB8Unorm:
        case Format::EACR11Unorm:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 8;
            info.blockExtent = {4, 4};
            info.compressed = true;
            return info;

        // 压缩格式（4x4, 16B/block）
        case Format::BC3Unorm:
        case Format::BC5Unorm:
        case Format::BC6HUFloat:
        case Format::BC7Unorm:
        case Format::ASTC4x4Unorm:
        case Format::ETC2RGBA8Unorm:
        case Format::EACRG11Unorm:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 16;
            info.blockExtent = {4, 4};
            info.compressed = true;
            return info;

        case Format::BC7UnormSrgb:
        case Format::ASTC4x4UnormSrgb:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 16;
            info.blockExtent = {4, 4};
            info.compressed = true;
            info.srgb = true;
            return info;

        case Format::ASTC6x6Unorm:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 16;
            info.blockExtent = {6, 6};
            info.compressed = true;
            return info;

        case Format::ASTC6x6UnormSrgb:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 16;
            info.blockExtent = {6, 6};
            info.compressed = true;
            info.srgb = true;
            return info;

        case Format::ASTC8x8Unorm:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 16;
            info.blockExtent = {8, 8};
            info.compressed = true;
            return info;

        case Format::ASTC8x8UnormSrgb:
            if (aspect != TextureAspect::All) return info;
            info.bytesPerBlock = 16;
            info.blockExtent = {8, 8};
            info.compressed = true;
            info.srgb = true;
            return info;
    }
    return info;
}

bool AreFormatsCopyCompatible(Format a, Format b) {
    if (a == Format::Undefined || b == Format::Undefined) return false;
    if (a == b) return true;
    // 颜色格式仅允许仅 sRGB 编码差异的同布局格式（Q-76）
    if ((a == Format::RGBA8Unorm && b == Format::RGBA8UnormSrgb) ||
        (a == Format::RGBA8UnormSrgb && b == Format::RGBA8Unorm)) {
        return true;
    }
    if ((a == Format::BGRA8Unorm && b == Format::BGRA8UnormSrgb) ||
        (a == Format::BGRA8UnormSrgb && b == Format::BGRA8Unorm)) {
        return true;
    }
    if ((a == Format::BC7Unorm && b == Format::BC7UnormSrgb) ||
        (a == Format::BC7UnormSrgb && b == Format::BC7Unorm) ||
        (a == Format::ASTC4x4Unorm && b == Format::ASTC4x4UnormSrgb) ||
        (a == Format::ASTC4x4UnormSrgb && b == Format::ASTC4x4Unorm) ||
        (a == Format::ASTC6x6Unorm && b == Format::ASTC6x6UnormSrgb) ||
        (a == Format::ASTC6x6UnormSrgb && b == Format::ASTC6x6Unorm) ||
        (a == Format::ASTC8x8Unorm && b == Format::ASTC8x8UnormSrgb) ||
        (a == Format::ASTC8x8UnormSrgb && b == Format::ASTC8x8Unorm)) {
        return true;
    }
    return false;
}

bool AreFormatsViewPhysicallyCompatible(Format baseFormat, Format viewFormat) {
    if (baseFormat == Format::Undefined || viewFormat == Format::Undefined) return false;
    if (baseFormat == viewFormat) return true;
    const FormatInfo a = GetStaticFormatInfo(baseFormat, TextureAspect::All);
    const FormatInfo b = GetStaticFormatInfo(viewFormat, TextureAspect::All);
    if (a.depth || a.stencil || b.depth || b.stencil) return false;
    if (a.compressed != b.compressed) return false;
    if (a.blockExtent != b.blockExtent) return false;
    if (a.bytesPerBlock == 0 || a.bytesPerBlock != b.bytesPerBlock) return false;
    return true;
}

}  // namespace rhi
