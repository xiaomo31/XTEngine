#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "renderer/assets/meshlet_builder.h"
#include "rhi/core/types.h"

namespace renderer::assets {

struct LoadedTexture {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba8;
};

enum class AlphaMode : uint32_t {
    Opaque = 0,
    Mask = 1,
    Blend = 2,
};

struct LoadedMaterial {
    std::string name;
    float baseColorFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 0.0f;
    float roughnessFactor = 0.6f;
    float emissiveFactor[3] = {0.0f, 0.0f, 0.0f};
    float emissiveStrength = 1.0f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    float alphaCutoff = 0.5f;
    AlphaMode alphaMode = AlphaMode::Opaque;
    bool doubleSided = false;
    bool unlit = false;
    int32_t baseColorTextureIndex = -1;
    int32_t metallicRoughnessTextureIndex = -1;
    int32_t normalTextureIndex = -1;
    int32_t occlusionTextureIndex = -1;
    int32_t emissiveTextureIndex = -1;
};

struct LoadedPrimitiveInstance {
    std::string name;
    uint32_t firstVertex = 0;
    uint32_t vertexCount = 0;
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    uint32_t firstMeshlet = 0;
    uint32_t meshletCount = 0;
    uint32_t materialIndex = 0;
    BoundingSphere worldBound{};
};

struct LoadedSceneAsset {
    std::string sourcePath;
    std::vector<SceneVertex> vertices;
    std::vector<uint32_t> indices;
    MeshletBuildOutput meshlets;
    std::vector<LoadedMaterial> materials;
    std::vector<LoadedTexture> textures;
    std::vector<LoadedPrimitiveInstance> primitives;
    BoundingSphere sceneBound{};
};

// 解码内置支持的图像格式（PNG 含 RFC1951 Inflate 与全滤波、24/32-bit BMP、TGA、PPM P6）为 RGBA8
[[nodiscard]] rhi::Result DecodeImageBytes(std::span<const uint8_t> bytes,
                                           LoadedTexture& outTexture);

// 从内存加载 .glb（二进制 glTF 2.0）或 .gltf（JSON，支持 Base64 data URI 与外部 .bin/贴图）
[[nodiscard]] rhi::Result LoadGltfFromMemory(std::span<const uint8_t> bytes,
                                             const std::string& baseDir,
                                             LoadedSceneAsset& outAsset);

// 从磁盘路径加载 .gltf / .glb 模型，自动遍历节点层级、补齐法线/UV 并切分 Meshlet
[[nodiscard]] rhi::Result LoadGltfFromFile(const std::string& filePath,
                                           LoadedSceneAsset& outAsset);

}  // namespace renderer::assets
