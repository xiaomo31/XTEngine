#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "engine/core/job_system.h"
#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/renderer/assets/meshlet_builder.h"
#include "engine/renderer/scene_renderer.h"

namespace engine::physics {

struct ClothSystemStats {
    uint32_t activeCloths = 0u;
    uint32_t totalNodes = 0u;
    uint32_t totalConstraints = 0u;
    float lastStepMs = 0.0f;
    float maxNodeSpeed = 0.0f;
    bool allFinite = true;
};

// E17 (ENG-C-19): Zero-dependency multi-core XPBD Cloth & Sail solver with structural/shear/bend
// compliance constraints, mast/pole capsule anti-penetration, ocean-wind aerodynamic lift/drag,
// bit-exact determinism, and zero-WaitIdle dynamic vertex stream GPU upload.
class ClothSolver {
public:
    ClothSolver() = default;
    ~ClothSolver() = default;

    ClothSolver(const ClothSolver&) = delete;
    ClothSolver& operator=(const ClothSolver&) = delete;

    void SetGravity(const Vec3& g) noexcept { gravity_ = g; }
    void SetWindOverride(bool enabled, const Vec3& baseWindVec = {10.0f, 0.5f, 4.0f}) noexcept {
        useWindOverride_ = enabled;
        windOverride_ = baseWindVec;
    }

    // Fixed-step deterministic XPBD simulation across all ClothComponent entities (JobSystem parallel)
    void Step(ecs::World& world, float fixedDt, JobSystem* jobs = nullptr);

    // Zero-WaitIdle dynamic mesh registration & per-frame pooled vertex stream upload into SceneRenderer
    void SyncToRenderer(ecs::World& world, renderer::SceneRenderer* renderer);

    // Releases all simulation states & unregisters dynamic cloth meshes cleanly (zero WaitIdle)
    void Reset(renderer::SceneRenderer* renderer = nullptr);

    // Read-only node world positions for deterministic testing & anti-penetration verification
    bool GetClothNodeWorldPositions(ecs::EntityId entity, std::vector<Vec3>& outPositions) const;
    uint32_t GetClothDynamicMeshId(ecs::EntityId entity) const noexcept;
    const ClothSystemStats& GetStats() const noexcept { return stats_; }

private:
    struct DistanceConstraint {
        uint16_t a = 0u;
        uint16_t b = 0u;
        float restLen = 0.0f;
        float compliance = 0.0002f;
    };

    struct ClothInstance {
        ecs::EntityId entity = ecs::kInvalidEntity;
        uint32_t gridW = 0u;
        uint32_t gridH = 0u;
        float sizeW = 0.0f;
        float sizeH = 0.0f;
        uint32_t pinMask = 0u;

        std::vector<Vec3> restLocalPos;
        std::vector<Vec3> worldPos;
        std::vector<Vec3> prevWorldPos;
        std::vector<Vec3> vel;
        std::vector<float> invMass;  // 0.0 = pinned anchor, 1.0 = free node
        std::vector<Vec3> nodeNormals;
        std::vector<Vec3> aeroForces;
        std::vector<Vec3> localPosScratch;
        std::vector<DistanceConstraint> constraints;
        std::vector<float> lambdas;

        // Cached world transform & inverse rigid frame for this tick
        Mat4 worldMatrix = Mat4::Identity();
        Vec3 worldOrigin{};
        Vec3 basisX{1.0f, 0.0f, 0.0f};
        Vec3 basisY{0.0f, 1.0f, 0.0f};
        Vec3 basisZ{0.0f, 0.0f, 1.0f};
        Vec3 invScaleSq{1.0f, 1.0f, 1.0f};

        // Per-tick parameter snapshot for parallel worker safety (zero ECS reads in worker threads!)
        float stretchCompliance = 0.0002f;
        float bendCompliance = 0.04f;
        float windLiftDrag = 1.0f;
        float damping = 0.015f;
        float gravityScale = 0.85f;
        uint32_t substeps = 4u;
        bool enableCapsule = false;
        Vec3 capsuleWorldA{};
        Vec3 capsuleWorldB{};
        float capsuleWorldRadius = 0.14f;

        // Two-sided SceneVertex stream (front + back face for crisp double-sided PBR + CSM shadows)
        std::vector<renderer::assets::SceneVertex> vertices;
        std::vector<uint32_t> indices;
        uint32_t gpuMeshId = renderer::SceneRenderer::kInvalidDynamicMeshId;
        bool gpuMeshNeedsRegister = true;
        bool verticesDirty = true;
        float maxNodeSpeed = 0.0f;
        bool allFinite = true;
    };

    void RebuildClothTopology(ClothInstance& inst, const ecs::ClothComponent& comp,
                              const Mat4& worldMat);
    static void SimulateSingleCloth(ClothInstance& inst, const Vec3& gravity,
                                    const Vec3& baseWind, float simTime, float fixedDt);
    static void RebuildTwoSidedVertices(ClothInstance& inst);

    Vec3 gravity_{0.0f, -9.81f, 0.0f};
    bool useWindOverride_ = false;
    Vec3 windOverride_{10.0f, 0.4f, 4.0f};
    float simTime_ = 0.0f;
    std::unordered_map<uint64_t, ClothInstance> cloths_;
    ClothSystemStats stats_{};
};

}  // namespace engine::physics
