#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/physics/dynamic_bvh.h"
#include "engine/physics/joints.h"
#include "engine/physics/narrow_phase.h"
#include "engine/physics/ocean_height_field.h"

namespace engine::physics {

struct RayHit {
    bool hit = false;
    bool isStaticObstacle = false;
    ecs::EntityId entity = ecs::kInvalidEntity;
    float distance = 0.0f;
    Vec3 point{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

// E14: Lightweight world-space static obstacle collider (tree trunks, coastal basalt boulders)
// shared 1:1 between PhysicsWorld collision/raycasts and NavWorld obstacle baking (ENG-C-16).
struct StaticObstacleCollider {
    ecs::ColliderShape shape = ecs::ColliderShape::Capsule;  // Capsule or Sphere
    Vec3 center{0.0f, 0.0f, 0.0f};
    float radius = 0.32f;
    float halfHeight = 1.6f;
    uint32_t collisionLayer = 1u;
};

struct ContactEvent {
    ecs::EntityId entityA = ecs::kInvalidEntity;
    ecs::EntityId entityB = ecs::kInvalidEntity;
    Vec3 point{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    float penetration = 0.0f;
    bool isTrigger = false;
};

struct PhysicsStats {
    uint32_t totalBodies = 0u;
    uint32_t dynamicBodies = 0u;
    uint32_t awakeDynamicBodies = 0u;
    uint32_t sleepingDynamicBodies = 0u;
    uint32_t buoyantBodies = 0u;
    uint32_t kccCount = 0u;
    uint32_t bvhNodeCount = 0u;
    uint32_t broadphasePairs = 0u;
    uint32_t activeContacts = 0u;
    uint32_t activeJoints = 0u;
    uint32_t brokenJoints = 0u;
    uint64_t oceanFieldGeneration = 0u;
    float lastStepMs = 0.0f;
};

// Q-04: Abstract physics backend contract allowing future drop-in backends (e.g. Jolt)
// while keeping XTEngine's built-in zero-dependency physics engine as the default.
class IPhysicsWorld {
public:
    virtual ~IPhysicsWorld() = default;

    virtual void Step(ecs::World& world, float fixedDt) = 0;
    virtual void SyncBroadphase(ecs::World& world) = 0;
    virtual RayHit Raycast(const Vec3& origin, const Vec3& dir, float maxDist,
                           uint32_t layerMask = 0xFFFFFFFFu) const = 0;
    virtual void OverlapSphere(const Vec3& center, float radius,
                               std::vector<ecs::EntityId>& outEntities,
                               uint32_t layerMask = 0xFFFFFFFFu) const = 0;
    virtual void SetOceanHeightField(const float* heights, uint32_t gridRes, float patchSizeL1,
                                     float waterLevel, float patchSizeL2 = 7.5f,
                                     const float* dispX = nullptr, const float* dispZ = nullptr,
                                     uint64_t generation = 0u, float oceanTimeSec = 0.0f) = 0;
    virtual void SetOceanWaterLevel(float waterLevel) = 0;
    virtual OceanSample SampleOcean(float worldX, float worldZ) const = 0;
    virtual void ResetRuntimeState() = 0;
    virtual PhysicsStats GetStats() const noexcept = 0;
};

// E4: Built-in zero-dependency deterministic 3D Physics Engine:
//  - Dynamic AABB Tree (BVH) broad-phase + Raycast / Overlap queries
//  - Sphere / OBB / Capsule / StaticTriangleMesh narrow-phase (SAT + 4-pt clipping)
//  - 8-iteration Sequential Impulse rigid-body solver with Coulomb friction & Sleeping
//  - Multi-point Archimedes M23 FFT Ocean buoyancy & hydrodynamic drag
//  - Capsule Sweep-and-Slide Kinematic Character Controller (slope limit, auto step-up, swim)
class PhysicsWorld final : public IPhysicsWorld {
public:
    PhysicsWorld() = default;

    void SetGravity(const Vec3& g) noexcept { gravity_ = g; }
    Vec3 GetGravity() const noexcept { return gravity_; }
    void SetSolverIterations(uint32_t iters) noexcept {
        solverIterations_ = (iters < 1u) ? 1u : ((iters > 32u) ? 32u : iters);
    }

    // Registers optional world-space triangle soup for ColliderShape::StaticMesh entities
    void RegisterStaticTriangleMesh(ecs::EntityId entity, std::vector<Triangle> triangles);
    void UnregisterStaticTriangleMesh(ecs::EntityId entity);

    // E10: Registers shared exact CPU/GPU TerrainHeightFieldData for ColliderShape::HeightField
    void RegisterHeightField(ecs::EntityId entity, TerrainHeightFieldData heightField);
    void UnregisterHeightField(ecs::EntityId entity);
    bool SampleTerrainHeight(float worldX, float worldZ, float& outY, Vec3& outNormal) const;

    // E14: Registers static ecological obstacle colliders (trees/rocks) shared 1:1 with NavWorld (ENG-C-16)
    void RegisterStaticObstacles(ecs::EntityId ownerEntity,
                                 std::vector<StaticObstacleCollider> obstacles);
    void UnregisterStaticObstacles(ecs::EntityId ownerEntity);
    bool HasStaticObstacleOverlap(const Vec3& center, float radius,
                                  uint32_t layerMask = 0xFFFFFFFFu) const;
    uint32_t GetStaticObstacleCount() const noexcept;

    void Step(ecs::World& world, float fixedDt) override;
    void SyncBroadphase(ecs::World& world) override;

    RayHit Raycast(const Vec3& origin, const Vec3& dir, float maxDist,
                   uint32_t layerMask = 0xFFFFFFFFu) const override;

    void OverlapSphere(const Vec3& center, float radius, std::vector<ecs::EntityId>& outEntities,
                       uint32_t layerMask = 0xFFFFFFFFu) const override;

    void SetOceanHeightField(const float* heights, uint32_t gridRes, float patchSizeL1,
                             float waterLevel, float patchSizeL2 = 7.5f,
                             const float* dispX = nullptr, const float* dispZ = nullptr,
                             uint64_t generation = 0u, float oceanTimeSec = 0.0f) override;

    void SetOceanWaterLevel(float waterLevel) override;
    OceanSample SampleOcean(float worldX, float worldZ) const override;

    const OceanHeightField& GetOceanHeightField() const noexcept { return ocean_; }
    const std::vector<ContactEvent>& GetContactEvents() const noexcept { return contactEvents_; }

    void ResetRuntimeState() override;
    PhysicsStats GetStats() const noexcept override { return stats_; }

private:
    struct SimBody {
        ecs::EntityId entity = ecs::kInvalidEntity;
        ecs::BodyMotionType motionType = ecs::BodyMotionType::Static;
        bool hasRigidBody = false;
        bool isTrigger = false;
        bool isStaticObstacle = false;
        bool lockRotation = false;
        bool allowSleep = true;
        bool sleeping = false;
        bool submergedInOcean = false;
        uint32_t collisionLayer = 1u;
        uint32_t collisionMask = 0xFFFFFFFFu;

        float invMass = 0.0f;
        float restitution = 0.1f;
        float friction = 0.55f;
        float linearDamping = 0.04f;
        float angularDamping = 0.08f;
        float gravityScale = 1.0f;

        Vec3 position{};
        Quat rotation = Quat::Identity();
        Vec3 worldScale{1.0f, 1.0f, 1.0f};
        Vec3 localOffset{};
        Vec3 linearVelocity{};
        Vec3 angularVelocity{};
        Vec3 invInertiaLocal{};
        Mat3 invInertiaWorld = Mat3::Zero();

        WorldShape shape{};
        Aabb aabb{};
        int32_t bvhProxy = DynamicBvh::kNullNode;
    };

    struct SolverConstraint {
        uint32_t bodyA = 0u;
        uint32_t bodyB = 0u;
        float restitution = 0.0f;
        float friction = 0.5f;
        ContactManifold manifold{};
    };

    void RebuildBodiesAndBvh(ecs::World& world);
    void ApplyExternalAndBuoyancyForces(ecs::World& world, float fixedDt);
    void SolveConstraints(ecs::World& world, float fixedDt);
    void StepCharacterControllers(ecs::World& world, float fixedDt);
    bool ResolveCapsuleDepenetration(const WorldShape& cap, uint32_t excludeEntityIndex,
                                     Vec3& ioCenter, Vec3& outMaxNormal,
                                     std::vector<std::pair<uint32_t, Vec3>>* outDynamicPushes,
                                     float blockSteepSlopeMinY = -1.0f,
                                     float walkableVerticalLiftMinY = -1.0f) const;
    bool TestCapsuleOverlapSolid(const WorldShape& cap, uint32_t excludeEntityIndex) const;

    Vec3 gravity_{0.0f, -9.81f, 0.0f};
    uint32_t solverIterations_ = 8u;
    DynamicBvh bvh_{};
    OceanHeightField ocean_{};
    PhysicsStats stats_{};

    std::vector<SimBody> bodies_;
    std::vector<std::pair<uint32_t, uint32_t>> candidatePairs_;
    std::vector<SolverConstraint> constraints_;
    std::vector<ContactEvent> contactEvents_;
    JointConstraintSolver jointSolver_;
    std::unordered_map<uint64_t, std::vector<Triangle>> staticMeshes_;
    std::unordered_map<uint64_t, TerrainHeightFieldData> heightFields_;
    std::unordered_map<uint64_t, std::vector<StaticObstacleCollider>> staticObstacles_;
};

}  // namespace engine::physics
