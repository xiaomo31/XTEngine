#include "engine/terrain/terrain_system.h"

#include <algorithm>
#include <cmath>

#include "engine/renderer/scene_renderer.h"

namespace engine::terrain {
namespace {

float SmoothStep(float e0, float e1, float x) noexcept {
    const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

uint32_t Hash2D(int32_t x, int32_t z, uint32_t seed) noexcept {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(z) * 668265263u +
                 seed * 2246822519u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float ValueNoise2D(float x, float z, uint32_t seed) noexcept {
    const int32_t ix = static_cast<int32_t>(std::floor(x));
    const int32_t iz = static_cast<int32_t>(std::floor(z));
    const float fx = x - static_cast<float>(ix);
    const float fz = z - static_cast<float>(iz);
    const float ux = fx * fx * (3.0f - 2.0f * fx);
    const float uz = fz * fz * (3.0f - 2.0f * fz);

    auto randF = [&](int32_t gx, int32_t gz) {
        return static_cast<float>(Hash2D(gx, gz, seed) & 0xFFFFu) / 65535.0f;
    };
    const float v00 = randF(ix, iz);
    const float v10 = randF(ix + 1, iz);
    const float v01 = randF(ix, iz + 1);
    const float v11 = randF(ix + 1, iz + 1);
    const float nx0 = v00 + (v10 - v00) * ux;
    const float nx1 = v01 + (v11 - v01) * ux;
    return nx0 + (nx1 - nx0) * uz;
}

float Fbm2D(float x, float z, uint32_t seed, int octaves = 5) noexcept {
    float sum = 0.0f;
    float amp = 0.5f;
    float freq = 1.0f;
    float norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * ValueNoise2D(x * freq, z * freq, seed + static_cast<uint32_t>(i) * 97u);
        norm += amp;
        freq *= 2.04f;
        amp *= 0.50f;
    }
    return (norm > 1e-6f) ? (sum / norm) : 0.0f;
}

float RidgedFbm2D(float x, float z, uint32_t seed, int octaves = 4) noexcept {
    float sum = 0.0f;
    float amp = 0.5f;
    float freq = 1.0f;
    float norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        const float n = ValueNoise2D(x * freq, z * freq, seed + static_cast<uint32_t>(i) * 131u);
        const float ridge = 1.0f - std::fabs(2.0f * n - 1.0f);
        sum += amp * (ridge * ridge);
        norm += amp;
        freq *= 2.08f;
        amp *= 0.48f;
    }
    return (norm > 1e-6f) ? (sum / norm) : 0.0f;
}

}  // namespace

physics::TerrainHeightFieldData TerrainSystem::GenerateHarborArchipelago(
    uint32_t seed, uint32_t resolution, float worldSizeXZ, float heightScale, float originX,
    float originZ, float waterLevel) {
    physics::TerrainHeightFieldData hf{};
    hf.resolution = std::clamp(resolution, 33u, 513u);
    hf.originX = originX;
    hf.originZ = originZ;
    hf.worldSizeXZ = std::clamp(worldSizeXZ, 32.0f, 512.0f);
    const float clampedHeightScale = std::clamp(heightScale, 2.0f, 64.0f);
    hf.heights.resize(static_cast<size_t>(hf.resolution) * hf.resolution, waterLevel - 2.6f);

    const float step = hf.GetCellSize();
    const float minX = hf.GetMinX();
    const float minZ = hf.GetMinZ();
    const float scaleRatio = hf.worldSizeXZ / 160.0f;

    struct IslandDef {
        float cx;
        float cz;
        float rx;
        float rz;
        float peakFrac;
        float ridgeWeight;
    };
    // Sunset Harbor Archipelago framing the -Z golden sunset bay while keeping the central lagoon clear
    const IslandDef islands[5] = {
        // 1. North-West Volcanic Main Island (golden beach -> lush meadow -> basalt peak)
        {-27.0f * scaleRatio, -30.0f * scaleRatio, 27.0f * scaleRatio, 25.0f * scaleRatio, 1.00f,
         0.52f},
        // 2. North-East Headland Ridge (frames the right side of the sunset horizon)
        {32.0f * scaleRatio, -31.0f * scaleRatio, 26.0f * scaleRatio, 24.0f * scaleRatio, 0.86f,
         0.48f},
        // 3. West Walkable Meadow Peninsula (accessible straight from West edge of HarborDeck!)
        {-20.5f * scaleRatio, 3.0f * scaleRatio, 15.5f * scaleRatio, 13.5f * scaleRatio, 0.46f,
         0.16f},
        // 4. East Cove Isle (scenic coastal cove with sunlit grass)
        {42.0f * scaleRatio, 14.0f * scaleRatio, 19.0f * scaleRatio, 16.5f * scaleRatio, 0.58f,
         0.30f},
        // 5. South-West Archipelago Isle (balances 360-degree panorama & sailing horizon)
        {-35.0f * scaleRatio, 33.0f * scaleRatio, 21.0f * scaleRatio, 19.0f * scaleRatio, 0.66f,
         0.36f},
    };

    const float seabedY = waterLevel - 2.85f;
    for (uint32_t iz = 0u; iz < hf.resolution; ++iz) {
        const float wz = minZ + static_cast<float>(iz) * step;
        const float rzLocal = wz - originZ;
        for (uint32_t ix = 0u; ix < hf.resolution; ++ix) {
            const float wx = minX + static_cast<float>(ix) * step;
            const float rxLocal = wx - originX;

            // Multi-scale coherent noise for organic coastlines and rolling hills
            const float warpX = (Fbm2D(wx * 0.032f + 11.3f, wz * 0.032f - 4.7f, seed + 17u, 3) -
                                 0.5f) *
                                8.5f * scaleRatio;
            const float warpZ = (Fbm2D(wx * 0.032f - 7.1f, wz * 0.032f + 19.2f, seed + 53u, 3) -
                                 0.5f) *
                                8.5f * scaleRatio;
            const float wxW = rxLocal + warpX;
            const float wzW = rzLocal + warpZ;

            const float fbm = Fbm2D(wx * 0.048f, wz * 0.048f, seed + 101u, 5);
            const float fine = Fbm2D(wx * 0.16f, wz * 0.16f, seed + 307u, 3);
            const float ridge = RidgedFbm2D(wx * 0.055f, wz * 0.055f, seed + 509u, 4);

            float islandLift = 0.0f;
            for (const auto& isl : islands) {
                const float dx = (wxW - isl.cx) / std::max(isl.rx, 1.0f);
                const float dz = (wzW - isl.cz) / std::max(isl.rz, 1.0f);
                const float d = std::sqrt(dx * dx + dz * dz);
                if (d < 1.35f) {
                    const float radial = 1.0f - SmoothStep(0.08f, 1.15f, d);
                    const float gentleProfile = std::pow(radial, 1.35f);
                    const float summitShape =
                        (1.0f - isl.ridgeWeight) * (0.62f + 0.52f * fbm) +
                        isl.ridgeWeight * (0.45f + 0.85f * ridge);
                    const float h = clampedHeightScale * isl.peakFrac * gentleProfile * summitShape;
                    islandLift = std::max(islandLift, h);
                }
            }

            // Soft outer boundary fade so terrain edge always settles smoothly underwater
            const float edgeU = std::fabs(rxLocal) / (0.5f * hf.worldSizeXZ);
            const float edgeV = std::fabs(rzLocal) / (0.5f * hf.worldSizeXZ);
            const float edgeDist = std::max(edgeU, edgeV);
            const float edgeFade = 1.0f - SmoothStep(0.84f, 0.99f, edgeDist);
            islandLift *= edgeFade;

            float y = seabedY + islandLift + (fine - 0.5f) * 0.45f * SmoothStep(0.0f, 3.0f, islandLift);

            // Carve open Harbor Lagoon around HarborDeck (0,0) and South Jetty / Sailing channel (0, 10)
            {
                const float rCenter = std::sqrt(rxLocal * rxLocal + rzLocal * rzLocal);
                const float lagoonMask =
                    1.0f - SmoothStep(7.8f * scaleRatio, 12.2f * scaleRatio, rCenter);
                const float chDx = (rxLocal - 0.5f * scaleRatio) / (9.5f * scaleRatio);
                const float chDz = (rzLocal - 10.5f * scaleRatio) / (11.0f * scaleRatio);
                const float channelMask =
                    1.0f - SmoothStep(0.55f, 1.08f, std::sqrt(chDx * chDx + chDz * chDz));
                const float carve = std::clamp(std::max(lagoonMask, channelMask), 0.0f, 1.0f);
                if (carve > 0.001f) {
                    const float harborBedY = waterLevel - 2.55f;
                    y = y * (1.0f - carve) + std::min(y, harborBedY) * carve;
                }
            }

            // Walkable golden sandy beach causeway tucking cleanly under West edge of HarborDeck
            // (x = -3.64 .. -17.5, |z-0.4| < 3.6): zero water gap so both KCC and E11 NavMesh
            // walk seamlessly from HarborDeck straight onto the golden sand & West Meadow hills!
            {
                const float eastFade = SmoothStep(1.8f * scaleRatio, 2.95f * scaleRatio, -rxLocal);
                const float westFade = 1.0f - SmoothStep(15.0f * scaleRatio, 19.0f * scaleRatio, -rxLocal);
                const float sideFade =
                    1.0f - SmoothStep(1.8f * scaleRatio, 4.2f * scaleRatio,
                                      std::fabs(rzLocal - 0.4f * scaleRatio));
                const float cMask = eastFade * westFade * sideFade;
                if (cMask > 0.001f) {
                    const float tClimb =
                        std::clamp((-rxLocal - 3.6f * scaleRatio) / (13.4f * scaleRatio), 0.0f, 1.0f);
                    const float rampTargetY = 0.64f + tClimb * 2.45f + (fine - 0.5f) * 0.05f;
                    y = std::max(y, y * (1.0f - cMask) + rampTargetY * cMask);
                }
            }

            hf.heights[static_cast<size_t>(iz) * hf.resolution + ix] = y;
        }
    }

    hf.RecomputeMinMax();
    return hf;
}

std::vector<EcoPropPlacement> TerrainSystem::GenerateIslandEcology(
    const physics::TerrainHeightFieldData& hf, uint32_t seed, float waterLevel) {
    std::vector<EcoPropPlacement> out;
    if (!hf.IsValid()) return out;

    const float halfSize = hf.worldSizeXZ * 0.46f;
    const float cellStep = 3.4f;
    const int32_t gridHalf = static_cast<int32_t>(std::floor(halfSize / cellStep));
    const float scaleRatio = hf.worldSizeXZ / 160.0f;

    auto rand01 = [&](int32_t gx, int32_t gz, uint32_t salt) -> float {
        return static_cast<float>(Hash2D(gx, gz, seed ^ salt) & 0xFFFFu) / 65535.0f;
    };

    out.reserve(320);
    for (int32_t gz = -gridHalf; gz <= gridHalf; ++gz) {
        for (int32_t gx = -gridHalf; gx <= gridHalf; ++gx) {
            const float jx = (rand01(gx, gz, 0x11A3u) - 0.5f) * cellStep * 0.78f;
            const float jz = (rand01(gx, gz, 0x29B7u) - 0.5f) * cellStep * 0.78f;
            const float wx = hf.originX + static_cast<float>(gx) * cellStep + jx;
            const float wz = hf.originZ + static_cast<float>(gz) * cellStep + jz;
            const float rx = wx - hf.originX;
            const float rz = wz - hf.originZ;

            // Keep central HarborDeck lagoon, sailing channel, and West sandy beach causeway clear
            const float rCenter = std::sqrt(rx * rx + rz * rz);
            if (rCenter < 12.8f * scaleRatio) continue;
            if (rx > -19.0f * scaleRatio && rx < -2.2f * scaleRatio &&
                std::fabs(rz - 0.4f * scaleRatio) < 4.8f * scaleRatio) {
                continue;
            }

            float wy = 0.0f;
            Vec3 normal{0.0f, 1.0f, 0.0f};
            if (!hf.SampleHeightAndNormal(wx, wz, wy, normal)) continue;
            const float relH = wy - waterLevel;
            if (relH < 0.05f) continue;

            const float chance = rand01(gx, gz, 0x51F1u);
            EcoPropPlacement p{};
            bool chosen = false;

            // 1. Coastal Tropical Palms on warm sand & lower island terraces
            if (relH >= 0.65f && relH <= 4.40f && normal.y >= 0.80f && chance < 0.52f) {
                p.kind = renderer::passes::EcoPropKind::PalmTree;
                p.scale = 0.82f + rand01(gx, gz, 0x62C3u) * 0.44f;
                p.boundRadius = 3.2f;
                p.colliderRadius = 0.34f * p.scale;
                p.colliderHeight = 3.4f * p.scale;
                chosen = true;
            }
            // 2. Coastal Pines on lush emerald island hills & ridges
            else if (relH > 2.90f && relH <= 10.20f && normal.y >= 0.76f && chance < 0.58f) {
                p.kind = renderer::passes::EcoPropKind::PineTree;
                p.scale = 0.85f + rand01(gx, gz, 0x73D5u) * 0.48f;
                p.boundRadius = 3.4f;
                p.colliderRadius = 0.38f * p.scale;
                p.colliderHeight = 3.6f * p.scale;
                chosen = true;
            }
            // 3. Volcanic Basalt Coastal Boulders on shorelines, rocky cliffs & outcrops
            else if (relH >= 0.06f && relH <= 9.80f &&
                     ((relH < 1.45f && chance < 0.32f) ||
                      (normal.y < 0.84f && chance < 0.36f) ||
                      chance < 0.14f)) {
                p.kind = renderer::passes::EcoPropKind::BasaltRock;
                p.scale = 0.72f + rand01(gx, gz, 0x84E7u) * 0.65f;
                p.boundRadius = 1.85f;
                p.colliderRadius = 0.92f * p.scale;
                p.colliderHeight = 0.65f * p.scale;
                chosen = true;
            }

            if (!chosen) continue;

            // Enforce minimum horizontal clearance between props to prevent overlap
            bool tooClose = false;
            const float minSpacing = (p.kind == renderer::passes::EcoPropKind::BasaltRock) ? 2.4f : 2.9f;
            for (const auto& existing : out) {
                const float dx = wx - existing.position.x;
                const float dz = wz - existing.position.z;
                if (dx * dx + dz * dz < minSpacing * minSpacing) {
                    tooClose = true;
                    break;
                }
            }
            if (tooClose) continue;

            p.position = {wx, wy - 0.08f, wz};
            p.yawRad = rand01(gx, gz, 0x95F9u) * 6.2831853f;
            p.windPhase = rand01(gx, gz, 0xA60Bu) * 6.2831853f;
            out.push_back(p);
            if (out.size() >= renderer::passes::EcoPropPass::kMaxProps) break;
        }
        if (out.size() >= renderer::passes::EcoPropPass::kMaxProps) break;
    }

    return out;
}

void TerrainSystem::Reset(physics::PhysicsWorld* physics) {
    if (physics && activeEntity_ != ecs::kInvalidEntity) {
        physics->UnregisterHeightField(activeEntity_);
        physics->UnregisterStaticObstacles(activeEntity_);
    }
    activeEntity_ = ecs::kInvalidEntity;
    lastSeed_ = 0u;
    lastRes_ = 0u;
    lastWorldSize_ = 0.0f;
    lastHeightScale_ = 0.0f;
    lastOriginX_ = 0.0f;
    lastOriginZ_ = 0.0f;
    lastColliderEnabled_ = false;
    hasUploadedToRenderer_ = false;
    cachedHeightField_ = {};
    cachedEcoProps_.clear();
    stats_ = {};
}

void TerrainSystem::SyncWorld(ecs::World& world, physics::PhysicsWorld* physics,
                              renderer::SceneRenderer* renderer) {
    // Query ocean water level if available so coastal sand/seabed matches FFT Ocean seamlessly
    float waterLevel = -0.35f;
    world.ForEach<ecs::OceanComponent>([&](ecs::EntityId, const ecs::OceanComponent& oc) {
        if (oc.enabled) waterLevel = oc.waterLevel;
    });

    ecs::EntityId foundEntity = ecs::kInvalidEntity;
    ecs::TerrainComponent* foundTerrain = nullptr;
    world.ForEach<ecs::TerrainComponent>([&](ecs::EntityId e, ecs::TerrainComponent& tc) {
        if (foundEntity == ecs::kInvalidEntity) {
            foundEntity = e;
            foundTerrain = &tc;
        }
    });

    if (foundEntity == ecs::kInvalidEntity || !foundTerrain || !foundTerrain->enabled) {
        if (physics && activeEntity_ != ecs::kInvalidEntity) {
            physics->UnregisterHeightField(activeEntity_);
            physics->UnregisterStaticObstacles(activeEntity_);
            activeEntity_ = ecs::kInvalidEntity;
        }
        if (renderer) {
            (void)renderer->SetTerrainEnabled(false);
            renderer->SetEcoProps({});
        }
        cachedEcoProps_.clear();
        stats_.active = false;
        stats_.ecoPropCount = 0u;
        stats_.palmCount = 0u;
        stats_.pineCount = 0u;
        stats_.rockCount = 0u;
        return;
    }

    float originX = 0.0f;
    float originZ = 0.0f;
    if (const auto* tr = world.TryGet<ecs::TransformComponent>(foundEntity)) {
        originX = tr->position.x;
        originZ = tr->position.z;
    }

    const uint32_t clampedRes = std::clamp(foundTerrain->gridResolution, 33u, 513u);
    const float clampedSize = std::clamp(foundTerrain->worldSizeXZ, 32.0f, 512.0f);
    const float clampedHeight = std::clamp(foundTerrain->heightScale, 2.0f, 64.0f);
    const float clampedDensity = std::clamp(foundTerrain->foliageDensity, 0.0f, 1.0f);

    const bool entityChanged = (foundEntity != activeEntity_);
    const bool paramsChanged =
        foundTerrain->dirty || !cachedHeightField_.IsValid() || entityChanged ||
        foundTerrain->seed != lastSeed_ || clampedRes != lastRes_ ||
        std::fabs(clampedSize - lastWorldSize_) > 1e-3f ||
        std::fabs(clampedHeight - lastHeightScale_) > 1e-3f ||
        std::fabs(originX - lastOriginX_) > 1e-3f || std::fabs(originZ - lastOriginZ_) > 1e-3f;

    if (entityChanged && physics && activeEntity_ != ecs::kInvalidEntity) {
        physics->UnregisterHeightField(activeEntity_);
        physics->UnregisterStaticObstacles(activeEntity_);
    }

    if (paramsChanged) {
        cachedHeightField_ = GenerateHarborArchipelago(foundTerrain->seed, clampedRes, clampedSize,
                                                       clampedHeight, originX, originZ, waterLevel);
        cachedEcoProps_ = GenerateIslandEcology(cachedHeightField_, foundTerrain->seed, waterLevel);
        activeEntity_ = foundEntity;
        lastSeed_ = foundTerrain->seed;
        lastRes_ = clampedRes;
        lastWorldSize_ = clampedSize;
        lastHeightScale_ = clampedHeight;
        lastOriginX_ = originX;
        lastOriginZ_ = originZ;
        lastColliderEnabled_ = !foundTerrain->generateCollider;  // Force collider sync below
        hasUploadedToRenderer_ = false;
        foundTerrain->dirty = false;
        ++stats_.regenerationCount;
    }

    if (physics && (paramsChanged || foundTerrain->generateCollider != lastColliderEnabled_)) {
        if (foundTerrain->generateCollider) {
            if (!world.TryGet<ecs::TransformComponent>(foundEntity)) {
                world.Emplace<ecs::TransformComponent>(foundEntity);
            }
            auto* col = world.TryGet<ecs::ColliderComponent>(foundEntity);
            if (!col) {
                col = &world.Emplace<ecs::ColliderComponent>(foundEntity);
            }
            col->shape = ecs::ColliderShape::HeightField;
            col->isTrigger = false;
            physics->RegisterHeightField(foundEntity, cachedHeightField_);

            // E14 (ENG-C-16): Register exact trunk capsules & boulder spheres in PhysicsWorld
            std::vector<physics::StaticObstacleCollider> obstacles;
            obstacles.reserve(cachedEcoProps_.size());
            for (const auto& ep : cachedEcoProps_) {
                physics::StaticObstacleCollider obs{};
                if (ep.kind == renderer::passes::EcoPropKind::BasaltRock) {
                    obs.shape = ecs::ColliderShape::Sphere;
                    obs.radius = ep.colliderRadius;
                    obs.halfHeight = 0.0f;
                    obs.center = {ep.position.x, ep.position.y + ep.colliderRadius * 0.55f,
                                  ep.position.z};
                } else {
                    obs.shape = ecs::ColliderShape::Capsule;
                    obs.radius = ep.colliderRadius;
                    obs.halfHeight = std::max(0.4f, ep.colliderHeight * 0.5f - ep.colliderRadius);
                    obs.center = {ep.position.x, ep.position.y + ep.colliderHeight * 0.5f,
                                  ep.position.z};
                }
                obstacles.push_back(obs);
            }
            physics->RegisterStaticObstacles(foundEntity, std::move(obstacles));
        } else {
            physics->UnregisterHeightField(foundEntity);
            physics->UnregisterStaticObstacles(foundEntity);
        }
        lastColliderEnabled_ = foundTerrain->generateCollider;
    }

    if (renderer) {
        if (!hasUploadedToRenderer_ && cachedHeightField_.IsValid()) {
            renderer::passes::TerrainHeightFieldUpload up{};
            up.resolution = cachedHeightField_.resolution;
            up.originX = cachedHeightField_.originX;
            up.originZ = cachedHeightField_.originZ;
            up.worldSizeXZ = cachedHeightField_.worldSizeXZ;
            up.minY = cachedHeightField_.minY;
            up.maxY = cachedHeightField_.maxY;
            up.heights = cachedHeightField_.heights;
            renderer->SetTerrainHeightField(up);

            std::vector<renderer::passes::EcoPropInstanceGpu> gpuProps;
            gpuProps.reserve(cachedEcoProps_.size());
            for (const auto& ep : cachedEcoProps_) {
                renderer::passes::EcoPropInstanceGpu gp{};
                gp.posAndScale[0] = ep.position.x;
                gp.posAndScale[1] = ep.position.y;
                gp.posAndScale[2] = ep.position.z;
                gp.posAndScale[3] = ep.scale;
                gp.yawKindPhaseRadius[0] = ep.yawRad;
                gp.yawKindPhaseRadius[1] = static_cast<float>(static_cast<uint8_t>(ep.kind));
                gp.yawKindPhaseRadius[2] = ep.windPhase;
                gp.yawKindPhaseRadius[3] = ep.boundRadius;
                gpuProps.push_back(gp);
            }
            renderer->SetEcoProps(gpuProps);
            hasUploadedToRenderer_ = true;
        }
        renderer->SetTerrainFoliageDensity(clampedDensity);
        (void)renderer->SetTerrainEnabled(true);
    }

    uint32_t palms = 0u, pines = 0u, rocks = 0u;
    for (const auto& ep : cachedEcoProps_) {
        if (ep.kind == renderer::passes::EcoPropKind::PalmTree) ++palms;
        else if (ep.kind == renderer::passes::EcoPropKind::PineTree) ++pines;
        else ++rocks;
    }
    stats_.active = true;
    stats_.resolution = cachedHeightField_.resolution;
    stats_.worldSizeXZ = cachedHeightField_.worldSizeXZ;
    stats_.minY = cachedHeightField_.minY;
    stats_.maxY = cachedHeightField_.maxY;
    stats_.ecoPropCount = static_cast<uint32_t>(cachedEcoProps_.size());
    stats_.palmCount = palms;
    stats_.pineCount = pines;
    stats_.rockCount = rocks;
}

}  // namespace engine::terrain
