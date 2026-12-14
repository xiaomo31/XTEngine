#include "engine/physics/physics_world.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace engine::physics {

namespace {

constexpr float kPi = 3.14159265359f;

void ExtractWorldTRS(const Mat4& m, Vec3& outPos, Mat3& outRotMat, Quat& outQuat,
                     Vec3& outScale) noexcept {
    outPos = {m.m[12], m.m[13], m.m[14]};
    const Vec3 c0{m.m[0], m.m[1], m.m[2]};
    const Vec3 c1{m.m[4], m.m[5], m.m[6]};
    const Vec3 c2{m.m[8], m.m[9], m.m[10]};
    outScale = {
        std::max(Length(c0), 1e-4f),
        std::max(Length(c1), 1e-4f),
        std::max(Length(c2), 1e-4f),
    };
    const Vec3 r0 = c0 / outScale.x;
    const Vec3 r1 = c1 / outScale.y;
    const Vec3 r2 = c2 / outScale.z;
    outRotMat.c[0][0] = r0.x;
    outRotMat.c[0][1] = r0.y;
    outRotMat.c[0][2] = r0.z;
    outRotMat.c[1][0] = r1.x;
    outRotMat.c[1][1] = r1.y;
    outRotMat.c[1][2] = r1.z;
    outRotMat.c[2][0] = r2.x;
    outRotMat.c[2][1] = r2.y;
    outRotMat.c[2][2] = r2.z;

    // Extract unit quaternion from orthonormal rotation matrix
    const float trace = r0.x + r1.y + r2.z;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        outQuat = Quat::Normalize(
            {(r1.z - r2.y) / s, (r2.x - r0.z) / s, (r0.y - r1.x) / s, 0.25f * s});
    } else if (r0.x > r1.y && r0.x > r2.z) {
        const float s = std::sqrt(1.0f + r0.x - r1.y - r2.z) * 2.0f;
        outQuat = Quat::Normalize(
            {0.25f * s, (r1.x + r0.y) / s, (r2.x + r0.z) / s, (r1.z - r2.y) / s});
    } else if (r1.y > r2.z) {
        const float s = std::sqrt(1.0f + r1.y - r0.x - r2.z) * 2.0f;
        outQuat = Quat::Normalize(
            {(r1.x + r0.y) / s, 0.25f * s, (r2.y + r1.z) / s, (r2.x - r0.z) / s});
    } else {
        const float s = std::sqrt(1.0f + r2.z - r0.x - r1.y) * 2.0f;
        outQuat = Quat::Normalize(
            {(r2.x + r0.z) / s, (r2.y + r1.z) / s, 0.25f * s, (r0.y - r1.x) / s});
    }
}

Vec3 ComputeLocalInvInertia(const WorldShape& shape, float mass, bool lockRotation) noexcept {
    if (lockRotation || mass <= 1e-6f) return {0.0f, 0.0f, 0.0f};
    switch (shape.type) {
        case ecs::ColliderShape::Sphere: {
            const float r = std::max(shape.radius, 0.05f);
            const float inertia = 0.4f * mass * r * r;
            const float inv = 1.0f / std::max(inertia, 1e-5f);
            return {inv, inv, inv};
        }
        case ecs::ColliderShape::Box: {
            const float sx = std::max(shape.halfExtents.x * 2.0f, 0.05f);
            const float sy = std::max(shape.halfExtents.y * 2.0f, 0.05f);
            const float sz = std::max(shape.halfExtents.z * 2.0f, 0.05f);
            const float ix = (mass / 12.0f) * (sy * sy + sz * sz);
            const float iy = (mass / 12.0f) * (sx * sx + sz * sz);
            const float iz = (mass / 12.0f) * (sx * sx + sy * sy);
            return {1.0f / std::max(ix, 1e-5f), 1.0f / std::max(iy, 1e-5f),
                    1.0f / std::max(iz, 1e-5f)};
        }
        case ecs::ColliderShape::Capsule: {
            const float r = std::max(shape.radius, 0.05f);
            const float h = std::max(shape.halfHeight * 2.0f, 0.05f);
            const float iy = 0.5f * mass * r * r;
            const float ixz = (mass / 12.0f) * (3.0f * r * r + h * h);
            return {1.0f / std::max(ixz, 1e-5f), 1.0f / std::max(iy, 1e-5f),
                    1.0f / std::max(ixz, 1e-5f)};
        }
        case ecs::ColliderShape::StaticMesh:
        case ecs::ColliderShape::HeightField:
            return {0.0f, 0.0f, 0.0f};
    }
    return {0.0f, 0.0f, 0.0f};
}

void BuildTangentBasis(const Vec3& n, Vec3& outT1, Vec3& outT2) noexcept {
    const Vec3 ref = (std::fabs(n.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    outT1 = Normalize(Cross(ref, n));
    outT2 = Cross(n, outT1);
}

}  // namespace

void PhysicsWorld::RegisterStaticTriangleMesh(ecs::EntityId entity,
                                              std::vector<Triangle> triangles) {
    for (auto& tri : triangles) {
        tri.normal = Normalize(Cross(tri.b - tri.a, tri.c - tri.a));
    }
    staticMeshes_[entity.Pack()] = std::move(triangles);
}

void PhysicsWorld::UnregisterStaticTriangleMesh(ecs::EntityId entity) {
    staticMeshes_.erase(entity.Pack());
}

void PhysicsWorld::RegisterHeightField(ecs::EntityId entity, TerrainHeightFieldData heightField) {
    heightField.RecomputeMinMax();
    heightFields_[entity.Pack()] = std::move(heightField);
}

void PhysicsWorld::UnregisterHeightField(ecs::EntityId entity) {
    heightFields_.erase(entity.Pack());
}

bool PhysicsWorld::SampleTerrainHeight(float worldX, float worldZ, float& outY,
                                       Vec3& outNormal) const {
    for (const auto& [id, hf] : heightFields_) {
        if (hf.ContainsXZ(worldX, worldZ)) {
            return hf.SampleHeightAndNormal(worldX, worldZ, outY, outNormal);
        }
    }
    return false;
}

void PhysicsWorld::RegisterStaticObstacles(ecs::EntityId ownerEntity,
                                           std::vector<StaticObstacleCollider> obstacles) {
    if (obstacles.empty()) {
        staticObstacles_.erase(ownerEntity.Pack());
        return;
    }
    staticObstacles_[ownerEntity.Pack()] = std::move(obstacles);
}

void PhysicsWorld::UnregisterStaticObstacles(ecs::EntityId ownerEntity) {
    staticObstacles_.erase(ownerEntity.Pack());
}

uint32_t PhysicsWorld::GetStaticObstacleCount() const noexcept {
    uint32_t total = 0u;
    for (const auto& [id, list] : staticObstacles_) {
        total += static_cast<uint32_t>(list.size());
    }
    return total;
}

bool PhysicsWorld::HasStaticObstacleOverlap(const Vec3& center, float radius,
                                            uint32_t layerMask) const {
    if (bodies_.empty() || radius <= 0.0f) return false;
    WorldShape sphere{};
    sphere.type = ecs::ColliderShape::Sphere;
    sphere.center = center;
    sphere.radius = radius;
    const Aabb query = ComputeWorldAabb(sphere);
    bool overlapped = false;
    bvh_.QueryAabb(query, [&](int32_t, uint32_t bodyIdx) -> bool {
        const SimBody& b = bodies_[bodyIdx];
        if (!b.isStaticObstacle || b.isTrigger) return true;
        if ((b.collisionLayer & layerMask) == 0u) return true;
        ContactManifold m{};
        if (CollideShapes(sphere, b.shape, m) && m.count > 0u) {
            overlapped = true;
            return false;
        }
        return true;
    });
    return overlapped;
}

void PhysicsWorld::ResetRuntimeState() {
    bvh_.Clear();
    bodies_.clear();
    candidatePairs_.clear();
    constraints_.clear();
    contactEvents_.clear();
    jointSolver_.Reset();
    stats_ = {};
    stats_.oceanFieldGeneration = ocean_.GetGeneration();
}

void PhysicsWorld::SetOceanHeightField(const float* heights, uint32_t gridRes, float patchSizeL1,
                                       float waterLevel, float patchSizeL2, const float* dispX,
                                       const float* dispZ, uint64_t generation,
                                       float oceanTimeSec) {
    ocean_.SetGrid(heights, gridRes, patchSizeL1, waterLevel, patchSizeL2, dispX, dispZ, generation,
                   oceanTimeSec);
    stats_.oceanFieldGeneration = ocean_.GetGeneration();
}

void PhysicsWorld::SetOceanWaterLevel(float waterLevel) { ocean_.SetWaterLevelOnly(waterLevel); }

OceanSample PhysicsWorld::SampleOcean(float worldX, float worldZ) const {
    return ocean_.Sample(worldX, worldZ);
}

void PhysicsWorld::RebuildBodiesAndBvh(ecs::World& world) {
    (void)world.UpdateTransformHierarchy();

    bodies_.clear();
    bvh_.Clear();

    // Sync ocean water level from ECS OceanComponent if no explicit GPU grid overrides it yet
    world.ForEach<ecs::OceanComponent>([&](ecs::EntityId, const ecs::OceanComponent& oc) {
        if (oc.enabled && !ocean_.HasGrid()) {
            ocean_.SetWaterLevelOnly(oc.waterLevel);
        }
    });

    auto* colPool = world.TryGetPool<ecs::ColliderComponent>();
    if (!colPool) return;

    // Collect entities sorted by EntityId::index for strict determinism (ENG-C-04)
    const auto& colEnts = colPool->Entities();
    std::vector<ecs::EntityId> sortedEnts;
    sortedEnts.reserve(colEnts.size());
    for (ecs::EntityId e : colEnts) {
        if (world.IsAlive(e) && world.TryGet<ecs::TransformComponent>(e)) {
            sortedEnts.push_back(e);
        }
    }
    std::sort(sortedEnts.begin(), sortedEnts.end(),
              [](ecs::EntityId a, ecs::EntityId b) { return a.index < b.index; });

    bodies_.reserve(sortedEnts.size());
    for (ecs::EntityId e : sortedEnts) {
        const auto* tr = world.TryGet<ecs::TransformComponent>(e);
        const auto* col = world.TryGet<ecs::ColliderComponent>(e);
        const auto* rb = world.TryGet<ecs::RigidBodyComponent>(e);
        if (!tr || !col) continue;

        SimBody sb{};
        sb.entity = e;
        sb.isTrigger = col->isTrigger;
        sb.collisionLayer = col->collisionLayer;
        sb.collisionMask = col->collisionMask;
        sb.localOffset = col->offset;

        Vec3 worldPos{};
        Mat3 rotMat = Mat3::Identity();
        Quat worldRot = Quat::Identity();
        Vec3 worldScale{1.0f, 1.0f, 1.0f};
        ExtractWorldTRS(tr->worldMatrix, worldPos, rotMat, worldRot, worldScale);

        sb.position = worldPos;
        sb.rotation = worldRot;
        sb.worldScale = worldScale;

        if (rb) {
            sb.hasRigidBody = true;
            sb.motionType = (col->shape == ecs::ColliderShape::StaticMesh ||
                             col->shape == ecs::ColliderShape::HeightField)
                                ? ecs::BodyMotionType::Static
                                : rb->motionType;
            sb.lockRotation = rb->lockRotation;
            sb.allowSleep = rb->allowSleep;
            sb.sleeping = rb->sleeping && sb.allowSleep &&
                          (sb.motionType == ecs::BodyMotionType::Dynamic);
            sb.restitution = std::clamp(rb->restitution, 0.0f, 0.98f);
            sb.friction = std::clamp(rb->friction, 0.0f, 2.0f);
            sb.linearDamping = std::max(rb->linearDamping, 0.0f);
            sb.angularDamping = std::max(rb->angularDamping, 0.0f);
            sb.gravityScale = rb->gravityScale;
            sb.linearVelocity = rb->linearVelocity;
            sb.angularVelocity = rb->angularVelocity;
            if (sb.motionType == ecs::BodyMotionType::Dynamic && !sb.isTrigger) {
                const float clampedMass = std::max(rb->mass, 0.05f);
                sb.invMass = 1.0f / clampedMass;
            }
        } else {
            sb.motionType = ecs::BodyMotionType::Static;
        }

        // Build world-space shape
        sb.shape.type = col->shape;
        sb.shape.rotation = worldRot;
        sb.shape.rotMat = rotMat;
        sb.shape.center = worldPos + rotMat.MultiplyVec(col->offset * worldScale);
        if (col->shape == ecs::ColliderShape::Box) {
            sb.shape.halfExtents = {
                std::max(col->halfExtents.x * worldScale.x, 0.01f),
                std::max(col->halfExtents.y * worldScale.y, 0.01f),
                std::max(col->halfExtents.z * worldScale.z, 0.01f),
            };
        } else if (col->shape == ecs::ColliderShape::Sphere) {
            const float maxS = std::max({worldScale.x, worldScale.y, worldScale.z});
            sb.shape.radius = std::max(col->radius * maxS, 0.01f);
        } else if (col->shape == ecs::ColliderShape::Capsule) {
            const float xzScale = std::max(worldScale.x, worldScale.z);
            sb.shape.radius = std::max(col->radius * xzScale, 0.01f);
            sb.shape.halfHeight = std::max(col->halfHeight * worldScale.y, 0.0f);
        } else if (col->shape == ecs::ColliderShape::StaticMesh) {
            auto it = staticMeshes_.find(e.Pack());
            if (it != staticMeshes_.end()) {
                sb.shape.triangles = &it->second;
            }
        } else if (col->shape == ecs::ColliderShape::HeightField) {
            auto it = heightFields_.find(e.Pack());
            if (it != heightFields_.end()) {
                sb.shape.heightField = &it->second;
            }
        }

        if (sb.invMass > 0.0f) {
            const float mass = 1.0f / sb.invMass;
            sb.invInertiaLocal = ComputeLocalInvInertia(sb.shape, mass, sb.lockRotation);
            sb.invInertiaWorld = Mat3::RotateDiagonal(rotMat, sb.invInertiaLocal);
        }

        sb.aabb = ComputeWorldAabb(sb.shape);
        const uint32_t bodyIdx = static_cast<uint32_t>(bodies_.size());
        sb.bvhProxy = bvh_.InsertProxy(sb.aabb, bodyIdx);
        bodies_.push_back(sb);
    }

    // Append registered static ecological obstacle colliders (trees/boulders) in deterministic order
    if (!staticObstacles_.empty()) {
        std::vector<uint64_t> ownerKeys;
        ownerKeys.reserve(staticObstacles_.size());
        for (const auto& [key, list] : staticObstacles_) {
            if (!list.empty()) ownerKeys.push_back(key);
        }
        std::sort(ownerKeys.begin(), ownerKeys.end());
        for (uint64_t key : ownerKeys) {
            const ecs::EntityId owner{static_cast<uint32_t>(key & 0xFFFFFFFFull),
                                      static_cast<uint32_t>(key >> 32u)};
            const auto& list = staticObstacles_[key];
            for (const auto& obs : list) {
                SimBody sb{};
                sb.entity = owner;
                sb.motionType = ecs::BodyMotionType::Static;
                sb.isStaticObstacle = true;
                sb.collisionLayer = obs.collisionLayer;
                sb.collisionMask = 0xFFFFFFFFu;
                sb.position = obs.center;
                sb.shape.type = (obs.shape == ecs::ColliderShape::Sphere)
                                    ? ecs::ColliderShape::Sphere
                                    : ecs::ColliderShape::Capsule;
                sb.shape.center = obs.center;
                sb.shape.radius = std::max(obs.radius, 0.05f);
                sb.shape.halfHeight = std::max(obs.halfHeight, 0.0f);
                sb.shape.rotation = Quat::Identity();
                sb.shape.rotMat = Mat3::Identity();
                sb.aabb = ComputeWorldAabb(sb.shape);
                const uint32_t bodyIdx = static_cast<uint32_t>(bodies_.size());
                sb.bvhProxy = bvh_.InsertProxy(sb.aabb, bodyIdx);
                bodies_.push_back(sb);
            }
        }
    }
}

void PhysicsWorld::SyncBroadphase(ecs::World& world) {
    RebuildBodiesAndBvh(world);
    stats_.totalBodies = static_cast<uint32_t>(bodies_.size());
    stats_.bvhNodeCount = bvh_.GetNodeCount();
    stats_.oceanFieldGeneration = ocean_.GetGeneration();
}

void PhysicsWorld::ApplyExternalAndBuoyancyForces(ecs::World& world, float fixedDt) {
    uint32_t buoyantCount = 0u;
    const float gMag = std::max(Length(gravity_), 0.1f);

    for (auto& b : bodies_) {
        if (b.motionType != ecs::BodyMotionType::Dynamic || !b.hasRigidBody) continue;
        auto* rb = world.TryGet<ecs::RigidBodyComponent>(b.entity);
        if (!rb) continue;

        Vec3 totalForce = rb->accumulatedForce;
        Vec3 totalTorque = rb->accumulatedTorque;
        rb->accumulatedForce = {};
        rb->accumulatedTorque = {};

        const float mass = (b.invMass > 0.0f) ? (1.0f / b.invMass) : 1.0f;
        const bool hasExternalKick =
            (LengthSq(totalForce) > 1e-8f || LengthSq(totalTorque) > 1e-8f);
        if (hasExternalKick && b.sleeping) {
            b.sleeping = false;
            rb->WakeUp();
        }

        // Check M23 FFT Ocean multi-point Archimedes buoyancy
        float avgSubmersion = 0.0f;
        auto* bu = world.TryGet<ecs::BuoyancyComponent>(b.entity);
        if (bu && bu->enabled && bu->pointCount > 0u) {
            ++buoyantCount;
            const uint32_t ptCount = std::min(bu->pointCount, ecs::BuoyancyComponent::kMaxPoints);
            const float avgScale = (b.worldScale.x + b.worldScale.y + b.worldScale.z) * 0.3333333f;

            float subSum = 0.0f;
            float waveHeightSum = 0.0f;
            Vec3 buoyForceTotal{};
            Vec3 buoyTorqueTotal{};
            const float maxPointAccel = 4.2f * gMag;
            const float maxPointForce = (mass * maxPointAccel) / static_cast<float>(ptCount);

            for (uint32_t k = 0u; k < ptCount; ++k) {
                const auto& pt = bu->points[k];
                const Vec3 relWorld = b.shape.rotMat.MultiplyVec(pt.localOffset * b.worldScale);
                const Vec3 worldPt = b.position + relWorld;
                const float r = std::max(0.05f, pt.radius * avgScale);
                const OceanSample sample = ocean_.Sample(worldPt.x, worldPt.z);
                waveHeightSum += sample.surfaceY;

                const float depth = sample.surfaceY - (worldPt.y - r);
                const float sub = std::clamp(depth / (2.0f * r), 0.0f, 1.0f);
                subSum += sub;

                if (sub > 0.0f) {
                    // Exact spherical cap submersion fraction: h^2 * (3 - 2h)
                    const float volFrac = sub * sub * (3.0f - 2.0f * sub);
                    const float sphereVol = (4.0f / 3.0f) * kPi * r * r * r;
                    const float rawUpForce =
                        bu->waterDensity * sphereVol * volFrac * bu->volumeScale * gMag;
                    const float upForce = std::min(rawUpForce, maxPointForce);

                    // Upward Archimedes lift + subtle wave-normal tilt & horizontal FFT surge
                    Vec3 ptForce{
                        sample.displacement.x * bu->waveHorizontalPush * sub *
                            (mass / static_cast<float>(ptCount)),
                        upForce,
                        sample.displacement.z * bu->waveHorizontalPush * sub *
                            (mass / static_cast<float>(ptCount)),
                    };

                    // Per-point local hydrodynamic drag (stabilizes heave, pitch & roll naturally)
                    const Vec3 ptVel = b.linearVelocity + Cross(b.angularVelocity, relWorld);
                    const float dragCoeff =
                        std::min(bu->linearWaterDrag * sub * (mass / static_cast<float>(ptCount)),
                                 (0.65f * mass) / (fixedDt * static_cast<float>(ptCount)));
                    ptForce -= ptVel * dragCoeff;

                    buoyForceTotal += ptForce;
                    buoyTorqueTotal += Cross(relWorld, ptForce);
                }
            }

            avgSubmersion = subSum / static_cast<float>(ptCount);
            bu->lastSubmersionRatio = avgSubmersion;
            bu->lastWaveHeight = waveHeightSum / static_cast<float>(ptCount);

            if (avgSubmersion > 0.001f) {
                b.submergedInOcean = true;
                b.sleeping = false;
                rb->WakeUp();
                totalForce += buoyForceTotal;
                totalTorque += buoyTorqueTotal;
            }
        }

        if (b.sleeping) continue;

        // Gravity
        totalForce += gravity_ * (mass * b.gravityScale);

        // Semi-implicit Euler velocity integration
        b.linearVelocity += totalForce * (b.invMass * fixedDt);
        if (!b.lockRotation) {
            b.angularVelocity += b.invInertiaWorld.MultiplyVec(totalTorque) * fixedDt;
        } else {
            b.angularVelocity = {};
        }

        // Exponential damping (air + hydrodynamic angular drag)
        const float linDamp = std::exp(-b.linearDamping * fixedDt);
        const float extraAngDrag =
            (bu && bu->enabled && avgSubmersion > 0.0f) ? (bu->angularWaterDrag * avgSubmersion)
                                                        : 0.0f;
        const float angDamp = std::exp(-(b.angularDamping + extraAngDrag) * fixedDt);
        b.linearVelocity *= linDamp;
        b.angularVelocity *= angDamp;

        // Clamp extreme velocities for unconditional simulation stability
        const float vLenSq = LengthSq(b.linearVelocity);
        if (vLenSq > 2500.0f) {  // 50 m/s
            b.linearVelocity *= (50.0f / std::sqrt(vLenSq));
        }
        const float wLenSq = LengthSq(b.angularVelocity);
        if (wLenSq > 400.0f) {  // 20 rad/s
            b.angularVelocity *= (20.0f / std::sqrt(wLenSq));
        }
    }
    stats_.buoyantBodies = buoyantCount;
}

void PhysicsWorld::SolveConstraints(ecs::World& world, float fixedDt) {
    // 0. E17: Build entity->body lookup & prepare rigid-body joint constraints (warm-start + skip pairs)
    std::unordered_map<uint64_t, uint32_t> entityToBodyIdx;
    entityToBodyIdx.reserve(bodies_.size());
    std::vector<JointBodyView> jointBodyViews;
    jointBodyViews.reserve(bodies_.size());
    for (uint32_t bi = 0u; bi < bodies_.size(); ++bi) {
        auto& b = bodies_[bi];
        if (!b.isStaticObstacle && b.entity.IsValid()) {
            entityToBodyIdx[b.entity.Pack()] = bi;
        }
        JointBodyView v{};
        v.position = &b.position;
        v.rotation = &b.rotation;
        v.linearVelocity = &b.linearVelocity;
        v.angularVelocity = &b.angularVelocity;
        v.invInertiaWorld = &b.invInertiaWorld;
        v.invMass = b.invMass;
        v.lockRotation = b.lockRotation;
        v.sleeping = &b.sleeping;
        jointBodyViews.push_back(v);
    }
    std::unordered_set<uint64_t> skipJointPairs;
    jointSolver_.PrepareAndWarmStart(world, entityToBodyIdx, jointBodyViews, fixedDt,
                                     skipJointPairs);

    // 1. Broad-phase overlapping candidate pairs via DynamicBvh
    bvh_.CollectOverlappingPairs(candidatePairs_);
    stats_.broadphasePairs = static_cast<uint32_t>(candidatePairs_.size());

    constraints_.clear();
    contactEvents_.clear();

    // 2. Narrow-phase manifold generation & wake-up propagation
    uint32_t totalContacts = 0u;
    for (const auto& [idxA, idxB] : candidatePairs_) {
        if (!skipJointPairs.empty() &&
            skipJointPairs.find(JointConstraintSolver::PackBodyPairKey(idxA, idxB)) !=
                skipJointPairs.end()) {
            continue;
        }
        SimBody& a = bodies_[idxA];
        SimBody& b = bodies_[idxB];

        if ((a.collisionLayer & b.collisionMask) == 0u ||
            (b.collisionLayer & a.collisionMask) == 0u) {
            continue;
        }
        if (a.invMass == 0.0f && b.invMass == 0.0f) continue;
        if ((a.sleeping || a.invMass == 0.0f) && (b.sleeping || b.invMass == 0.0f)) continue;

        ContactManifold manifold{};
        if (!CollideShapes(a.shape, b.shape, manifold) || manifold.count == 0u) continue;

        const bool isTrig = a.isTrigger || b.isTrigger;
        contactEvents_.push_back(
            {a.entity, b.entity, manifold.points[0].point, manifold.points[0].normal,
             manifold.points[0].penetration, isTrig});
        if (isTrig) continue;

        // Wake up sleeping partner if an awake dynamic/kinematic body hits it
        if (a.sleeping && (!b.sleeping && b.motionType != ecs::BodyMotionType::Static)) {
            a.sleeping = false;
        }
        if (b.sleeping && (!a.sleeping && a.motionType != ecs::BodyMotionType::Static)) {
            b.sleeping = false;
        }

        SolverConstraint sc{};
        sc.bodyA = idxA;
        sc.bodyB = idxB;
        sc.restitution = std::max(a.restitution, b.restitution);
        sc.friction = std::sqrt(std::max(0.0f, a.friction * b.friction));
        sc.manifold = manifold;
        totalContacts += manifold.count;
        constraints_.push_back(sc);
    }
    stats_.activeContacts = totalContacts;

    const bool hasJoints = (jointSolver_.GetStats().activeJoints > 0u);
    if (constraints_.empty() && !hasJoints) {
        stats_.activeJoints = jointSolver_.GetStats().activeJoints;
        stats_.brokenJoints = jointSolver_.GetStats().brokenJoints;
        return;
    }

    // 3. Precompute contact effective masses, tangent frames & Baumgarte stabilization bias
    struct PrePoint {
        Vec3 rA{};
        Vec3 rB{};
        Vec3 t1{};
        Vec3 t2{};
        float kN = 0.0f;
        float kT1 = 0.0f;
        float kT2 = 0.0f;
        float bias = 0.0f;
    };
    struct PreConstraint {
        PrePoint pts[ContactManifold::kMaxContacts]{};
    };
    std::vector<PreConstraint> pre(constraints_.size());

    constexpr float kSlop = 0.005f;
    constexpr float kBaumgarte = 0.22f;
    constexpr float kRestitutionThreshold = 1.0f;

    for (size_t ci = 0; ci < constraints_.size(); ++ci) {
        const auto& sc = constraints_[ci];
        const SimBody& a = bodies_[sc.bodyA];
        const SimBody& b = bodies_[sc.bodyB];
        for (uint32_t pi = 0u; pi < sc.manifold.count; ++pi) {
            const ContactPoint& cp = sc.manifold.points[pi];
            PrePoint& pp = pre[ci].pts[pi];
            pp.rA = cp.point - a.position;
            pp.rB = cp.point - b.position;
            BuildTangentBasis(cp.normal, pp.t1, pp.t2);

            auto effMass = [&](const Vec3& axis) -> float {
                const Vec3 raCross = Cross(pp.rA, axis);
                const Vec3 rbCross = Cross(pp.rB, axis);
                const float angA = Dot(axis, Cross(a.invInertiaWorld.MultiplyVec(raCross), pp.rA));
                const float angB = Dot(axis, Cross(b.invInertiaWorld.MultiplyVec(rbCross), pp.rB));
                const float denom = a.invMass + b.invMass + angA + angB;
                return (denom > 1e-8f) ? (1.0f / denom) : 0.0f;
            };

            pp.kN = effMass(cp.normal);
            pp.kT1 = effMass(pp.t1);
            pp.kT2 = effMass(pp.t2);

            const Vec3 vA = a.linearVelocity + Cross(a.angularVelocity, pp.rA);
            const Vec3 vB = b.linearVelocity + Cross(b.angularVelocity, pp.rB);
            const float vRelN = Dot(vB - vA, cp.normal);

            const float baum =
                std::min((kBaumgarte / fixedDt) * std::max(cp.penetration - kSlop, 0.0f), 4.0f);
            const float bounce =
                (vRelN < -kRestitutionThreshold) ? (-sc.restitution * vRelN) : 0.0f;
            pp.bias = baum + bounce;
        }
    }

    // 4. Sequential Impulse iterations (Normal + Coulomb Tangent Friction)
    for (uint32_t iter = 0u; iter < solverIterations_; ++iter) {
        for (size_t ci = 0; ci < constraints_.size(); ++ci) {
            auto& sc = constraints_[ci];
            SimBody& a = bodies_[sc.bodyA];
            SimBody& b = bodies_[sc.bodyB];

            for (uint32_t pi = 0u; pi < sc.manifold.count; ++pi) {
                ContactPoint& cp = sc.manifold.points[pi];
                const PrePoint& pp = pre[ci].pts[pi];

                // Normal impulse
                {
                    const Vec3 vA = a.linearVelocity + Cross(a.angularVelocity, pp.rA);
                    const Vec3 vB = b.linearVelocity + Cross(b.angularVelocity, pp.rB);
                    const float vn = Dot(vB - vA, cp.normal);
                    const float dLambda = pp.kN * (-vn + pp.bias);
                    const float prevImp = cp.normalImpulse;
                    cp.normalImpulse = std::max(prevImp + dLambda, 0.0f);
                    const float apply = cp.normalImpulse - prevImp;

                    const Vec3 imp = cp.normal * apply;
                    if (a.invMass > 0.0f) {
                        a.linearVelocity -= imp * a.invMass;
                        a.angularVelocity -= a.invInertiaWorld.MultiplyVec(Cross(pp.rA, imp));
                    }
                    if (b.invMass > 0.0f) {
                        b.linearVelocity += imp * b.invMass;
                        b.angularVelocity += b.invInertiaWorld.MultiplyVec(Cross(pp.rB, imp));
                    }
                }

                // Friction impulse along tangent 1 & tangent 2 (Coulomb cone)
                const float maxFriction = sc.friction * cp.normalImpulse;
                if (maxFriction > 1e-8f) {
                    const Vec3 vA = a.linearVelocity + Cross(a.angularVelocity, pp.rA);
                    const Vec3 vB = b.linearVelocity + Cross(b.angularVelocity, pp.rB);
                    const Vec3 vRel = vB - vA;

                    const float dT1 = pp.kT1 * (-Dot(vRel, pp.t1));
                    const float dT2 = pp.kT2 * (-Dot(vRel, pp.t2));
                    float newT1 = cp.tangentImpulse1 + dT1;
                    float newT2 = cp.tangentImpulse2 + dT2;
                    const float tMagSq = newT1 * newT1 + newT2 * newT2;
                    if (tMagSq > maxFriction * maxFriction) {
                        const float scale = maxFriction / std::sqrt(tMagSq);
                        newT1 *= scale;
                        newT2 *= scale;
                    }
                    const float applyT1 = newT1 - cp.tangentImpulse1;
                    const float applyT2 = newT2 - cp.tangentImpulse2;
                    cp.tangentImpulse1 = newT1;
                    cp.tangentImpulse2 = newT2;

                    const Vec3 fImp = pp.t1 * applyT1 + pp.t2 * applyT2;
                    if (a.invMass > 0.0f) {
                        a.linearVelocity -= fImp * a.invMass;
                        a.angularVelocity -= a.invInertiaWorld.MultiplyVec(Cross(pp.rA, fImp));
                    }
                    if (b.invMass > 0.0f) {
                        b.linearVelocity += fImp * b.invMass;
                        b.angularVelocity += b.invInertiaWorld.MultiplyVec(Cross(pp.rB, fImp));
                    }
                }
            }
        }
        // E17: Coupled Sequential Impulse joint iteration
        jointSolver_.SolveVelocityIteration(jointBodyViews, fixedDt);
    }

    jointSolver_.FinalizeStep(fixedDt);
    stats_.activeJoints = jointSolver_.GetStats().activeJoints;
    stats_.brokenJoints = jointSolver_.GetStats().brokenJoints;

    // 5. Gentle direct positional projection to eliminate deep residual sink-in
    for (const auto& sc : constraints_) {
        SimBody& a = bodies_[sc.bodyA];
        SimBody& b = bodies_[sc.bodyB];
        const float totalInvMass = a.invMass + b.invMass;
        if (totalInvMass <= 1e-8f) continue;

        float maxPen = 0.0f;
        Vec3 corrNormal{0.0f, 1.0f, 0.0f};
        for (uint32_t pi = 0u; pi < sc.manifold.count; ++pi) {
            if (sc.manifold.points[pi].penetration > maxPen) {
                maxPen = sc.manifold.points[pi].penetration;
                corrNormal = sc.manifold.points[pi].normal;
            }
        }
        if (maxPen > kSlop) {
            const float corrMag = std::min((maxPen - kSlop) * 0.35f, 0.12f) / totalInvMass;
            const Vec3 corr = corrNormal * corrMag;
            if (a.invMass > 0.0f) a.position -= corr * a.invMass;
            if (b.invMass > 0.0f) b.position += corr * b.invMass;
        }
    }
}

bool PhysicsWorld::TestCapsuleOverlapSolid(const WorldShape& cap,
                                           uint32_t excludeEntityIndex) const {
    const Aabb query = ComputeWorldAabb(cap);
    bool overlapped = false;
    bvh_.QueryAabb(query, [&](int32_t, uint32_t bodyIdx) {
        const SimBody& b = bodies_[bodyIdx];
        if (b.isTrigger || b.entity.index == excludeEntityIndex) return true;
        ContactManifold m{};
        if (CollideShapes(cap, b.shape, m) && m.count > 0u) {
            for (uint32_t i = 0u; i < m.count; ++i) {
                if (m.points[i].penetration > 0.002f) {
                    overlapped = true;
                    return false;
                }
            }
        }
        return true;
    });
    return overlapped;
}

bool PhysicsWorld::ResolveCapsuleDepenetration(
    const WorldShape& baseCap, uint32_t excludeEntityIndex, Vec3& ioCenter, Vec3& outMaxNormal,
    std::vector<std::pair<uint32_t, Vec3>>* outDynamicPushes, float blockSteepSlopeMinY,
    float walkableVerticalLiftMinY) const {
    bool anyHit = false;
    outMaxNormal = {0.0f, 0.0f, 0.0f};
    float bestUpDot = -2.0f;

    for (int iter = 0; iter < 8; ++iter) {
        WorldShape cap = baseCap;
        cap.center = ioCenter;
        const Aabb query = ComputeWorldAabb(cap);

        bool iterMoved = false;
        bvh_.QueryAabb(query, [&](int32_t, uint32_t bodyIdx) {
            const SimBody& b = bodies_[bodyIdx];
            if (b.isTrigger || b.entity.index == excludeEntityIndex) return true;
            ContactManifold m{};
            if (!CollideShapes(cap, b.shape, m) || m.count == 0u) return true;

            // Resolve ONLY the single deepest contact per body per iteration so multi-triangle
            // manifolds (HeightField / StaticMesh) never stack stale penetrations and bounce!
            uint32_t bestIdx = 0u;
            for (uint32_t i = 1u; i < m.count; ++i) {
                if (m.points[i].penetration > m.points[bestIdx].penetration) {
                    bestIdx = i;
                }
            }
            const ContactPoint& cp = m.points[bestIdx];
            if (cp.penetration <= 1e-4f) return true;

            // cp.normal points from capsule A -> obstacle B, so push capsule along -cp.normal
            const Vec3 pushDir = -cp.normal;
            if (walkableVerticalLiftMinY > 0.0f && pushDir.y >= walkableVerticalLiftMinY) {
                // Walkable ground contact: resolve purely along +Y so standing still or walking on
                // a slope has ZERO artificial downhill horizontal drift!
                ioCenter.y += cp.penetration / std::max(pushDir.y, walkableVerticalLiftMinY);
            } else if (blockSteepSlopeMinY > 0.0f && pushDir.y > 0.01f &&
                       pushDir.y < blockSteepSlopeMinY) {
                // Unwalkable steep slope: block horizontal ascent cleanly without lifting Y
                Vec3 horiz{pushDir.x, 0.0f, pushDir.z};
                const float hLen = Length(horiz);
                if (hLen > 1e-4f) {
                    ioCenter += (horiz / hLen) * (cp.penetration / std::max(hLen, 0.25f));
                } else {
                    ioCenter += pushDir * cp.penetration;
                }
            } else {
                ioCenter += pushDir * cp.penetration;
            }
            cap.center = ioCenter;
            anyHit = true;
            iterMoved = true;

            if (pushDir.y > bestUpDot) {
                bestUpDot = pushDir.y;
                outMaxNormal = pushDir;
            }
            if (outDynamicPushes && b.motionType == ecs::BodyMotionType::Dynamic &&
                b.invMass > 0.0f) {
                outDynamicPushes->emplace_back(bodyIdx, cp.normal);
            }
            return true;
        });
        if (!iterMoved) break;
    }
    return anyHit;
}

void PhysicsWorld::StepCharacterControllers(ecs::World& world, float fixedDt) {
    auto* kccPool = world.TryGetPool<ecs::CharacterControllerComponent>();
    if (!kccPool) {
        stats_.kccCount = 0u;
        return;
    }

    std::vector<ecs::EntityId> kccEnts;
    for (ecs::EntityId e : kccPool->Entities()) {
        if (world.IsAlive(e) && world.TryGet<ecs::TransformComponent>(e)) {
            kccEnts.push_back(e);
        }
    }
    std::sort(kccEnts.begin(), kccEnts.end(),
              [](ecs::EntityId a, ecs::EntityId b) { return a.index < b.index; });
    stats_.kccCount = static_cast<uint32_t>(kccEnts.size());

    std::vector<std::pair<uint32_t, Vec3>> dynamicPushes;

    for (ecs::EntityId e : kccEnts) {
        auto* tr = world.TryGet<ecs::TransformComponent>(e);
        auto* kcc = world.TryGet<ecs::CharacterControllerComponent>(e);
        if (!tr || !kcc) continue;

        const float minWalkableY =
            std::cos(std::clamp(kcc->maxSlopeAngleDeg, 5.0f, 85.0f) * (kPi / 180.0f));
        Vec3 pos = tr->position;

        WorldShape cap{};
        cap.type = ecs::ColliderShape::Capsule;
        cap.center = pos;
        cap.rotation = Quat::Identity();
        cap.rotMat = Mat3::Identity();
        cap.radius = std::max(kcc->radius, 0.1f);
        cap.halfHeight = std::max(kcc->halfHeight, 0.05f);

        // Check M23 FFT ocean depth for wading / swimming
        const OceanSample oceanSample = ocean_.Sample(pos.x, pos.z);
        const float feetY = pos.y - (cap.halfHeight + cap.radius);
        const float waterDepth = oceanSample.surfaceY - feetY;
        const bool wasSwimming = kcc->isSwimming;
        kcc->isSwimming = (waterDepth > 0.42f);

        // Desired horizontal velocity
        Vec3 moveDir{kcc->desiredMoveDir.x, 0.0f, kcc->desiredMoveDir.z};
        const float moveMag = Length(moveDir);
        if (moveMag > 1e-4f) {
            moveDir = moveDir * (1.0f / std::max(moveMag, 1.0f));
        } else {
            moveDir = {};
        }

        const float maxSpd =
            kcc->moveSpeed * (kcc->sprint ? kcc->sprintMultiplier : 1.0f) *
            (kcc->isSwimming ? 0.68f : 1.0f);
        const Vec3 targetHoriz = moveDir * maxSpd;
        const float accelBlend = kcc->isGrounded ? 1.0f : (kcc->isSwimming ? 0.28f : 0.22f);
        kcc->velocity.x = Lerp(kcc->velocity.x, targetHoriz.x, accelBlend);
        kcc->velocity.z = Lerp(kcc->velocity.z, targetHoriz.z, accelBlend);

        // Jump handling (from ground or boosting out of ocean waves)
        if (kcc->jumpRequested) {
            if (kcc->isGrounded || kcc->isSwimming) {
                kcc->velocity.y = kcc->jumpSpeed;
                kcc->isGrounded = false;
            }
            kcc->jumpRequested = false;
        }

        // Gravity or Ocean Swim Buoyancy
        if (kcc->isSwimming) {
            const float targetSwimCenterY = oceanSample.surfaceY + 0.15f;
            const float errY = targetSwimCenterY - pos.y;
            kcc->velocity.y += (errY * kcc->swimBuoyancyAccel - kcc->velocity.y * 5.5f) * fixedDt;
            // Subtle ocean swell drift while swimming
            kcc->velocity.x += oceanSample.displacement.x * 0.25f * fixedDt;
            kcc->velocity.z += oceanSample.displacement.z * 0.25f * fixedDt;
        } else if (!kcc->isGrounded || kcc->velocity.y > 0.0f) {
            kcc->velocity.y = std::max(kcc->velocity.y - kcc->gravity * fixedDt, -28.0f);
        } else {
            kcc->velocity.y = -0.85f;  // Smooth downward stick force on walkable hills & slopes
        }

        const bool wasGrounded = kcc->isGrounded;
        dynamicPushes.clear();

        // 1. Horizontal sweep-and-slide + Auto Step-Up for stairs/plinth ledges
        const Vec3 horizDelta{kcc->velocity.x * fixedDt, 0.0f, kcc->velocity.z * fixedDt};
        const float desiredHorizLen = Length(horizDelta);
        if (desiredHorizLen > 1e-6f) {
            Vec3 slidPos = pos + horizDelta;
            Vec3 hitNormal{};
            const bool hitHoriz = ResolveCapsuleDepenetration(cap, e.index, slidPos, hitNormal,
                                                              &dynamicPushes, minWalkableY);

            const float slidDist =
                Length(Vec3{slidPos.x - pos.x, 0.0f, slidPos.z - pos.z});

            // Attempt automatic step-up when blocked horizontally by a step <= stepHeight
            bool steppedUp = false;
            if (hitHoriz && (wasGrounded || wasSwimming) && kcc->stepHeight > 0.02f &&
                hitNormal.y < minWalkableY && slidDist < desiredHorizLen * 0.92f) {
                const float sh = kcc->stepHeight;
                WorldShape upCap = cap;
                upCap.center = {pos.x, pos.y + sh, pos.z};
                if (!TestCapsuleOverlapSolid(upCap, e.index)) {
                    // Probe ahead beyond capsule hemisphere lip to verify a genuine flat walkable
                    // step exists (rejects tall walls and unwalkable steep slopes cleanly)
                    const Vec3 hDir = horizDelta / desiredHorizLen;
                    const float probeLen = std::max(desiredHorizLen, cap.radius * 1.10f);
                    Vec3 probePos = {pos.x + hDir.x * probeLen, pos.y + sh,
                                     pos.z + hDir.z * probeLen};
                    Vec3 probeSideN{};
                    ResolveCapsuleDepenetration(cap, e.index, probePos, probeSideN, nullptr,
                                                minWalkableY);

                    const float stepDrop = sh + 0.06f;
                    constexpr int kDropSubSteps = 8;
                    bool landedOnStep = false;
                    Vec3 landedNormal{0.0f, 1.0f, 0.0f};
                    float landedY = pos.y;
                    for (int s = 1; s <= kDropSubSteps; ++s) {
                        Vec3 dropPos = probePos;
                        dropPos.y -= (stepDrop / static_cast<float>(kDropSubSteps));
                        Vec3 dn{};
                        if (ResolveCapsuleDepenetration(cap, e.index, dropPos, dn, nullptr)) {
                            probePos = dropPos;
                            if (dn.y >= minWalkableY) {
                                landedOnStep = true;
                                landedNormal = dn;
                                landedY = dropPos.y;
                            }
                            break;
                        }
                        probePos = dropPos;
                    }

                    const float probeProgress =
                        Length(Vec3{probePos.x - pos.x, 0.0f, probePos.z - pos.z});
                    if (landedOnStep && landedY > pos.y + 0.01f &&
                        landedY <= pos.y + sh + 0.04f && probeProgress > slidDist + 0.05f) {
                        // Advance smoothly at frame speed onto the detected step top
                        Vec3 stepPos = {pos.x + horizDelta.x, landedY, pos.z + horizDelta.z};
                        Vec3 finalN{};
                        ResolveCapsuleDepenetration(cap, e.index, stepPos, finalN, nullptr);
                        pos = stepPos;
                        kcc->isGrounded = true;
                        kcc->groundNormal = landedNormal;
                        steppedUp = true;
                    }
                }
            }

            if (!steppedUp) {
                pos = slidPos;
            }
        }

        // 2. Vertical movement & ground / ceiling contact resolution
        const Vec3 vertStart = pos;
        pos.y += kcc->velocity.y * fixedDt;
        Vec3 vertNormal{};
        const float vertWalkableLiftMinY = (kcc->velocity.y <= 0.05f) ? minWalkableY : -1.0f;
        const bool hitVert = ResolveCapsuleDepenetration(
            cap, e.index, pos, vertNormal, &dynamicPushes, -1.0f, vertWalkableLiftMinY);

        if (hitVert && vertNormal.y >= minWalkableY && kcc->velocity.y <= 0.05f) {
            kcc->isGrounded = true;
            kcc->groundNormal = vertNormal;
            kcc->velocity.y = 0.0f;
        } else if (hitVert && vertNormal.y < -0.5f && kcc->velocity.y > 0.0f) {
            // Ceiling hit
            kcc->velocity.y = 0.0f;
            kcc->isGrounded = false;
        } else if (hitVert && vertNormal.y > 0.05f && vertNormal.y < minWalkableY &&
                   kcc->velocity.y <= 0.0f) {
            // Too steep to stand on -> slide down the steep slope cleanly
            kcc->isGrounded = false;
            kcc->groundNormal = vertNormal;
            const Vec3 slideVel = kcc->velocity - vertNormal * Dot(kcc->velocity, vertNormal);
            kcc->velocity = slideVel;
        } else {
            // Ground snap probe when walking down gentle ramps/steps
            kcc->isGrounded = false;
            if (wasGrounded && kcc->velocity.y <= 0.0f && !kcc->isSwimming) {
                Vec3 snapPos = pos;
                snapPos.y -= 0.18f;
                Vec3 snapNormal{};
                if (ResolveCapsuleDepenetration(cap, e.index, snapPos, snapNormal, nullptr, -1.0f,
                                                minWalkableY) &&
                    snapNormal.y >= minWalkableY && snapPos.y >= vertStart.y - 0.20f) {
                    pos = snapPos;
                    kcc->isGrounded = true;
                    kcc->groundNormal = snapNormal;
                    kcc->velocity.y = 0.0f;
                }
            }
        }

        // 3. Transfer realistic push impulses to dynamic rigid bodies touched by the KCC
        if (!dynamicPushes.empty() && desiredHorizLen > 1e-4f) {
            for (const auto& [bodyIdx, pushDir] : dynamicPushes) {
                if (bodyIdx >= bodies_.size()) continue;
                auto* rb = world.TryGet<ecs::RigidBodyComponent>(bodies_[bodyIdx].entity);
                if (!rb || rb->motionType != ecs::BodyMotionType::Dynamic) continue;
                Vec3 horizPush{pushDir.x, 0.0f, pushDir.z};
                if (LengthSq(horizPush) < 1e-6f) continue;
                horizPush = Normalize(horizPush);
                const float pushStrength = std::clamp(rb->mass * 3.8f, 1.5f, 35.0f);
                rb->AddImpulse(horizPush * (pushStrength * fixedDt * 8.0f));
            }
        }

        tr->SetPosition(pos);
        if (moveMag > 0.08f) {
            const float targetYaw = std::atan2(moveDir.x, moveDir.z);
            const Quat targetRot = Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, targetYaw);
            tr->SetRotation(Quat::Slerp(tr->rotation, targetRot, std::min(1.0f, fixedDt * 12.0f)));
        }
    }
}

void PhysicsWorld::Step(ecs::World& world, float fixedDt) {
    if (fixedDt <= 0.0f) return;
    const auto t0 = std::chrono::steady_clock::now();

    // 1. Rebuild body snapshots & Dynamic BVH broad-phase from ECS World
    RebuildBodiesAndBvh(world);

    // 2. Apply gravity, external forces & multi-point M23 FFT Ocean buoyancy
    ApplyExternalAndBuoyancyForces(world, fixedDt);

    // 3. Broad-phase + Narrow-phase + 8-iteration Sequential Impulse contact & joint solver
    SolveConstraints(world, fixedDt);

    // 4. Integrate dynamic body positions & orientations, evaluate Sleeping, write back to ECS
    uint32_t dynCount = 0u;
    uint32_t awakeCount = 0u;
    uint32_t sleepCount = 0u;

    constexpr float kSleepLinSq = 0.08f * 0.08f;
    constexpr float kSleepAngSq = 0.12f * 0.12f;
    constexpr float kSleepDelaySec = 0.50f;

    for (auto& b : bodies_) {
        if (b.motionType != ecs::BodyMotionType::Dynamic || !b.hasRigidBody) continue;
        ++dynCount;

        auto* tr = world.TryGet<ecs::TransformComponent>(b.entity);
        auto* rb = world.TryGet<ecs::RigidBodyComponent>(b.entity);
        if (!tr || !rb) continue;

        if (!b.sleeping) {
            b.position += b.linearVelocity * fixedDt;
            if (!b.lockRotation && LengthSq(b.angularVelocity) > 1e-10f) {
                b.rotation = Quat::IntegrateAngular(b.rotation, b.angularVelocity, fixedDt);
            }

            // Evaluate sleep criterion (never sleep while actively buoyed by waves!)
            if (b.allowSleep && !b.submergedInOcean &&
                LengthSq(b.linearVelocity) < kSleepLinSq &&
                LengthSq(b.angularVelocity) < kSleepAngSq) {
                rb->sleepTimer += fixedDt;
                if (rb->sleepTimer >= kSleepDelaySec) {
                    b.sleeping = true;
                    b.linearVelocity = {};
                    b.angularVelocity = {};
                }
            } else {
                rb->sleepTimer = 0.0f;
            }
        }

        rb->linearVelocity = b.linearVelocity;
        rb->angularVelocity = b.angularVelocity;
        rb->sleeping = b.sleeping;

        if (b.sleeping) {
            ++sleepCount;
        } else {
            ++awakeCount;
            tr->SetPosition(b.position);
            tr->SetRotation(b.rotation);
        }
    }

    // Refresh BVH shapes with post-step dynamic positions before stepping KCC
    for (auto& b : bodies_) {
        if (b.motionType == ecs::BodyMotionType::Dynamic && !b.sleeping) {
            b.shape.rotation = b.rotation;
            b.shape.rotMat = Mat3::FromQuat(b.rotation);
            b.shape.center = b.position + b.shape.rotMat.MultiplyVec(b.localOffset * b.worldScale);
            const Aabb updated = ComputeWorldAabb(b.shape);
            bvh_.UpdateProxy(b.bvhProxy, updated, b.linearVelocity * fixedDt);
            b.aabb = updated;
        }
    }

    // 5. Step Kinematic Character Controllers (Sweep-and-Slide + Auto Step-Up + Ocean Swim)
    StepCharacterControllers(world, fixedDt);

    // 6. Propagate updated transforms immediately so children (e.g. boat lantern) stay locked
    (void)world.UpdateTransformHierarchy();

    const auto t1 = std::chrono::steady_clock::now();
    stats_.totalBodies = static_cast<uint32_t>(bodies_.size());
    stats_.dynamicBodies = dynCount;
    stats_.awakeDynamicBodies = awakeCount;
    stats_.sleepingDynamicBodies = sleepCount;
    stats_.bvhNodeCount = bvh_.GetNodeCount();
    stats_.oceanFieldGeneration = ocean_.GetGeneration();
    stats_.lastStepMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
}

RayHit PhysicsWorld::Raycast(const Vec3& origin, const Vec3& dir, float maxDist,
                             uint32_t layerMask) const {
    RayHit best{};
    const float dirLenSq = LengthSq(dir);
    if (dirLenSq < 1e-10f || maxDist <= 0.0f || bodies_.empty()) return best;

    const Vec3 unitDir = dir / std::sqrt(dirLenSq);
    float closestDist = maxDist;

    bvh_.Raycast(origin, unitDir, maxDist,
                 [&](int32_t, uint32_t bodyIdx, float curMax) -> float {
                     const SimBody& b = bodies_[bodyIdx];
                     if ((b.collisionLayer & layerMask) == 0u) return curMax;
                     float t = 0.0f;
                     Vec3 n{};
                     if (RaycastShape(origin, unitDir, curMax, b.shape, t, n) &&
                         t < closestDist) {
                         closestDist = t;
                         best.hit = true;
                         best.isStaticObstacle = b.isStaticObstacle;
                         best.entity = b.entity;
                         best.distance = t;
                         best.point = origin + unitDir * t;
                         best.normal = n;
                         return t;
                     }
                     return curMax;
                 });

    return best;
}

void PhysicsWorld::OverlapSphere(const Vec3& center, float radius,
                                 std::vector<ecs::EntityId>& outEntities,
                                 uint32_t layerMask) const {
    outEntities.clear();
    if (radius <= 0.0f || bodies_.empty()) return;

    WorldShape sph{};
    sph.type = ecs::ColliderShape::Sphere;
    sph.center = center;
    sph.radius = radius;
    const Aabb query = ComputeWorldAabb(sph);

    bvh_.QueryAabb(query, [&](int32_t, uint32_t bodyIdx) {
        const SimBody& b = bodies_[bodyIdx];
        if ((b.collisionLayer & layerMask) == 0u) return true;
        ContactManifold m{};
        if (CollideShapes(sph, b.shape, m) && m.count > 0u) {
            outEntities.push_back(b.entity);
        }
        return true;
    });
}

}  // namespace engine::physics
