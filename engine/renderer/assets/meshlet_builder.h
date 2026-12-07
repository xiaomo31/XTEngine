#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace renderer::assets {

constexpr uint32_t kMaxMeshletVertices = 64;
constexpr uint32_t kMaxMeshletTriangles = 64;

struct SceneVertex {
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    float nx = 0.0f, ny = 1.0f, nz = 0.0f;
    float u = 0.0f, v = 0.0f;
    float tx = 1.0f, ty = 0.0f, tz = 0.0f, tw = 1.0f;  // 切线 xyz 与副切线手性 w (+1/-1)
};
static_assert(sizeof(SceneVertex) == 48, "SceneVertex must match 48-byte GPU layout");

struct alignas(16) MeshletGpuDesc {
    uint32_t vertexOffset = 0;
    uint32_t vertexCount = 0;
    uint32_t triangleOffset = 0;
    uint32_t triangleCount = 0;
    float boundSphere[4] = {0.0f, 0.0f, 0.0f, 0.0f};       // xyz = local center, w = local radius
    float coneApexAndCutoff[4] = {0.0f, 0.0f, 0.0f, 1.0f}; // xyz = local apex, w = sin(halfAngle) (>=1 disables)
    float coneAxisAndPad[4] = {0.0f, 1.0f, 0.0f, 0.0f};    // xyz = unit average normal
};
static_assert(sizeof(MeshletGpuDesc) == 64, "MeshletGpuDesc must match 64-byte std430 layout");

struct MeshletClusterItem {
    uint32_t instanceIndex = 0;
    uint32_t meshletIndex = 0;
};
static_assert(sizeof(MeshletClusterItem) == 8, "MeshletClusterItem must match uvec2");

struct BoundingSphere {
    float cx = 0.0f, cy = 0.0f, cz = 0.0f;
    float radius = 0.0f;
};

struct MeshletBuildOutput {
    std::vector<MeshletGpuDesc> meshlets;
    std::vector<uint32_t> vertexIndices;    // 全局顶点索引池（含 baseVertexOffset）
    std::vector<uint32_t> packedTriangles;  // 每三角形打包为 i0 | (i1 << 8) | (i2 << 16)
};

// 计算点集精确保守包围球（AABB 中心 + 最大距离）
BoundingSphere ComputeBoundingSphere(std::span<const SceneVertex> vertices);

// 根据三角网格位置/法线/UV 导数自动生成正交化切线与手性（Mikkt-style Gram-Schmidt）
void ComputeVertexTangents(std::span<SceneVertex> vertices, std::span<const uint32_t> indices);

// 将任意三角网格切分为满足顶点/图元上限的 Meshlet 簇，并计算每簇局部包围球与法线锥背面剔除参数
MeshletBuildOutput BuildMeshlets(std::span<const SceneVertex> vertices,
                                 std::span<const uint32_t> indices,
                                 uint32_t baseVertexOffset = 0,
                                 uint32_t maxVertices = kMaxMeshletVertices,
                                 uint32_t maxTriangles = kMaxMeshletTriangles);

// 追加切分结果到已有合并池（用于多 Primitive glTF 场景）
void AppendMeshlets(MeshletBuildOutput& dst, std::span<const SceneVertex> vertices,
                    std::span<const uint32_t> indices, uint32_t baseVertexOffset,
                    uint32_t& outFirstMeshlet, uint32_t& outMeshletCount,
                    uint32_t maxVertices = kMaxMeshletVertices,
                    uint32_t maxTriangles = kMaxMeshletTriangles);

}  // namespace renderer::assets
