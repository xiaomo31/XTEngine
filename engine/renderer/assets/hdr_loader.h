#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "engine/rhi/core/types.h"

namespace renderer::assets {

struct LoadedHdrImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<float> rgba32f;  // length = width * height * 4 (linear HDR RGB + 1.0f alpha)
};

// 将线性 float32 转换为 IEEE-754 binary16 (half float) 位模式
[[nodiscard]] uint16_t Float32ToFloat16(float value) noexcept;

// 将 RGBA32F 图像打包为 RGBA16F 字节流供 GPU RGBA16Float 纹理上传
[[nodiscard]] std::vector<uint16_t> PackRgba32fToRgba16f(const LoadedHdrImage& image);

// 从内存解析 Radiance .hdr（RGBE，支持未压缩、旧 RLE 与新式自适应扫描线 RLE）
[[nodiscard]] rhi::Result LoadRadianceHdrFromMemory(std::span<const uint8_t> bytes,
                                                    LoadedHdrImage& outImage);

// 从磁盘文件加载 Radiance .hdr 等距柱状环境贴图
[[nodiscard]] rhi::Result LoadRadianceHdrFromFile(const std::string& filePath,
                                                  LoadedHdrImage& outImage);

// 将 RGBA32F 图像编码为标准 Radiance .hdr (RGBE RLE) 字节流（供资产生成与回归测试使用）
[[nodiscard]] rhi::Result EncodeRadianceHdrToMemory(const LoadedHdrImage& image,
                                                    std::vector<uint8_t>& outBytes,
                                                    bool useRle = true);

}  // namespace renderer::assets
