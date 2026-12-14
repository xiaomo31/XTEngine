#pragma once

#include <cmath>
#include <cstdint>

#include "engine/renderer/scene/fps_camera.h"
#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

struct alignas(16) ClusterLightGpu {
    float posAndRadius[4] = {0.0f, 3.0f, 0.0f, 10.0f};
    float colorAndIntensity[4] = {1.0f, 0.9f, 0.8f, 4.0f};
    float dirAndInnerCos[4] = {0.0f, -1.0f, 0.0f, -2.0f};
    float outerCosAndType[4] = {-2.0f, 0.0f, 0.0f, 0.0f};  // y=0 Point, y=1 Spot

    static ClusterLightGpu MakePoint(float x, float y, float z, float radius, float r, float g,
                                     float b, float intensity) noexcept {
        ClusterLightGpu lt{};
        lt.posAndRadius[0] = x;
        lt.posAndRadius[1] = y;
        lt.posAndRadius[2] = z;
        lt.posAndRadius[3] = radius;
        lt.colorAndIntensity[0] = r;
        lt.colorAndIntensity[1] = g;
        lt.colorAndIntensity[2] = b;
        lt.colorAndIntensity[3] = intensity;
        lt.outerCosAndType[1] = 0.0f;
        return lt;
    }

    static ClusterLightGpu MakeSpot(float x, float y, float z, float radius, float dx, float dy,
                                    float dz, float innerAngleDeg, float outerAngleDeg, float r,
                                    float g, float b, float intensity) noexcept {
        ClusterLightGpu lt = MakePoint(x, y, z, radius, r, g, b, intensity);
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len > 1e-5f) {
            lt.dirAndInnerCos[0] = dx / len;
            lt.dirAndInnerCos[1] = dy / len;
            lt.dirAndInnerCos[2] = dz / len;
        } else {
            lt.dirAndInnerCos[0] = 0.0f;
            lt.dirAndInnerCos[1] = -1.0f;
            lt.dirAndInnerCos[2] = 0.0f;
        }
        constexpr float kDegToRad = 3.14159265359f / 180.0f;
        lt.dirAndInnerCos[3] = std::cos(innerAngleDeg * kDegToRad);
        lt.outerCosAndType[0] = std::cos(outerAngleDeg * kDegToRad);
        lt.outerCosAndType[1] = 1.0f;
        return lt;
    }
};
static_assert(sizeof(ClusterLightGpu) == 64, "ClusterLightGpu must match std430 layout");

struct alignas(16) ClusterCullUniformBlock {
    scene::Mat4 viewMatrix{};
    scene::Mat4 invProjMatrix{};
    uint32_t gridDimsAndLightCount[4] = {16u, 9u, 24u, 0u};
    float depthParams[4] = {0.1f, 120.0f, 64.0f, 0.0f};
};
static_assert(sizeof(ClusterCullUniformBlock) == 160, "ClusterCullUniformBlock must match std140");

// M12 + M28：Clustered Forward+ 3D 视锥分簇光源剔除通道（16×9×24 = 3456 簇，最多 1024 盏点光源/聚光灯）
class ClusteredLightPass {
public:
    static constexpr uint32_t kGridX = 16;
    static constexpr uint32_t kGridY = 9;
    static constexpr uint32_t kGridZ = 24;
    static constexpr uint32_t kTotalClusters = kGridX * kGridY * kGridZ;  // 3456
    static constexpr uint32_t kMaxLights = 1024;
    static constexpr uint32_t kMaxLightsPerCluster = 64;

    ClusteredLightPass() = default;
    ~ClusteredLightPass();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    rhi::Handle<rhi::Buffer> GetLightBuffer() const noexcept { return lightBuffer_; }
    rhi::Handle<rhi::Buffer> GetClusterGridBuffer() const noexcept { return clusterGridBuffer_; }
    rhi::Handle<rhi::Buffer> GetClusterIndexBuffer() const noexcept { return clusterIndexBuffer_; }

    [[nodiscard]] rhi::Result RecordCull(rhi::CommandList& cmd,
                                         rhi::DescriptorCache& descriptorCache,
                                         rhi::Handle<rhi::Buffer> cullUbo) const;

    static void ComputeLogZSliceParams(float nearZ, float farZ, float& outScale,
                                       float& outBias) noexcept {
        const float n = (nearZ > 1e-3f) ? nearZ : 1e-3f;
        const float f = (farZ > n + 1.0f) ? farZ : (n + 1.0f);
        const float invLogRatio = static_cast<float>(kGridZ) / std::log2(f / n);
        outScale = invLogRatio;
        outBias = -std::log2(n) * invLogRatio;
    }

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;

    rhi::Handle<rhi::Buffer> lightBuffer_{};
    rhi::Handle<rhi::Buffer> clusterGridBuffer_{};
    rhi::Handle<rhi::Buffer> clusterIndexBuffer_{};

    rhi::Handle<rhi::Shader> cullCs_{};
    rhi::Handle<rhi::BindingLayout> cullBL_{};
    rhi::Handle<rhi::PipelineLayout> cullPL_{};
    rhi::Handle<rhi::Pipeline> cullPipeline_{};
};

}  // namespace renderer::passes
