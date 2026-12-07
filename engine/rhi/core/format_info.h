#pragma once

#include "engine/rhi/core/types.h"

namespace rhi {

// 静态物理格式信息查询（4.2 & 附录 D）
FormatInfo GetStaticFormatInfo(Format format, TextureAspect aspect = TextureAspect::All);

// 检查两个颜色/深度格式是否允许在 CopyTexture 中互相拷贝（4.3 & Q-76）
bool AreFormatsCopyCompatible(Format a, Format b);

// 检查两个格式是否物理兼容（用于 allowedViewFormats 静态校验，4.10 & Q-142）
bool AreFormatsViewPhysicallyCompatible(Format baseFormat, Format viewFormat);

// 检查采样数是否为 2 的幂且在 supportedSampleCounts 中
bool IsPowerOfTwo(uint32_t v);
uint32_t SampleCountToBit(uint32_t sampleCount);

}  // namespace rhi
