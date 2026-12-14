#include "engine/ecs/render_scene_bridge.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::ecs {

namespace {

inline bool NearlyEq(float a, float b, float eps = 1e-4f) noexcept {
    return std::fabs(a - b) <= eps;
}

}  // namespace

bool RenderSceneBridge::NearlyEqualDesc(const renderer::DynamicInstanceDesc& a,
                                        const renderer::DynamicInstanceDesc& b) noexcept {
    return a.meshId == b.meshId && a.materialSlot == b.materialSlot && a.visible == b.visible &&
           NearlyEq(a.posX, b.posX) && NearlyEq(a.posY, b.posY) && NearlyEq(a.posZ, b.posZ) &&
           NearlyEq(a.radius, b.radius) && NearlyEq(a.color[0], b.color[0]) &&
           NearlyEq(a.color[1], b.color[1]) && NearlyEq(a.color[2], b.color[2]);
}

void RenderSceneBridge::Reset(renderer::SceneRenderer* renderer,
                              assets::AssetManager* assetManager) {
    if (renderer && renderer->IsDynamicEntityPoolActive()) {
        for (const auto& [entity, slot] : entityToSlot_) {
            (void)entity;
            renderer->ClearDynamicInstance(slot);
        }
    }
    if (assetManager) {
        for (const auto& [entity, bound] : entityAssets_) {
            (void)entity;
            if (bound.handle.IsValid()) {
                (void)assetManager->Release(bound.handle.id);
            }
        }
    }
    entityToSlot_.clear();
    slotToEntity_.clear();
    entityAssets_.clear();
    freeSlots_.clear();
    slotCache_.clear();
    nextFreshSlot_ = 0u;
    hadLightsLastFrame_ = false;
}

uint32_t RenderSceneBridge::FindSlot(EntityId e) const noexcept {
    auto it = entityToSlot_.find(e);
    if (it == entityToSlot_.end()) return std::numeric_limits<uint32_t>::max();
    return it->second;
}

EntityId RenderSceneBridge::FindEntityBySlot(uint32_t slot) const noexcept {
    if (slot >= slotToEntity_.size()) return kInvalidEntity;
    return slotToEntity_[slot];
}

BridgeSyncStats RenderSceneBridge::Sync(World& world, float interpAlpha,
                                        renderer::SceneRenderer& renderer, bool syncPrimaryCamera,
                                        assets::AssetManager* assetManager,
                                        vfx::ParticleSystem* particleSystem, float dtSeconds) {
    BridgeSyncStats stats{};
    const float alpha = std::clamp(interpAlpha, 0.0f, 1.0f);

    // Ensure world matrices are strictly up to date before rendering extraction
    (void)world.UpdateTransformHierarchy();

    // 1. Dynamic MeshRenderer sync (zero WaitIdle, recycled GPU slots, async mesh streaming)
    const uint32_t poolCap = renderer.GetDynamicEntityCapacity();
    stats.poolCapacity = poolCap;

    if (renderer.IsDynamicEntityPoolActive() && poolCap > 0u) {
        if (slotCache_.size() < poolCap) {
            slotCache_.resize(poolCap);
        }
        if (slotToEntity_.size() < poolCap) {
            slotToEntity_.resize(poolCap, kInvalidEntity);
        }

        // 1a. Reclaim slots & release asset references for destroyed/detached entities
        for (auto it = entityToSlot_.begin(); it != entityToSlot_.end();) {
            const EntityId eid = it->first;
            if (!world.IsAlive(eid) || !world.Has<MeshRendererComponent>(eid) ||
                !world.Has<TransformComponent>(eid)) {
                const uint32_t slot = it->second;
                renderer.ClearDynamicInstance(slot);
                if (slot < slotCache_.size()) {
                    slotCache_[slot].valid = false;
                }
                if (slot < slotToEntity_.size()) {
                    slotToEntity_[slot] = kInvalidEntity;
                }
                freeSlots_.push_back(slot);
                auto ait = entityAssets_.find(eid);
                if (ait != entityAssets_.end()) {
                    if (assetManager && ait->second.handle.IsValid()) {
                        (void)assetManager->Release(ait->second.handle.id);
                    }
                    entityAssets_.erase(ait);
                }
                it = entityToSlot_.erase(it);
                ++stats.removalsThisFrame;
            } else {
                ++it;
            }
        }

        // 1b. Upsert live renderable entities with interpolated world transforms & async mesh resolution
        world.ForEach<TransformComponent, MeshRendererComponent>(
            [&](EntityId eid, const TransformComponent& tr, MeshRendererComponent& mr) {
                uint32_t slot = std::numeric_limits<uint32_t>::max();
                auto it = entityToSlot_.find(eid);
                if (it != entityToSlot_.end()) {
                    slot = it->second;
                } else if (!freeSlots_.empty()) {
                    slot = freeSlots_.back();
                    freeSlots_.pop_back();
                    entityToSlot_.emplace(eid, slot);
                    slotToEntity_[slot] = eid;
                } else if (nextFreshSlot_ < poolCap) {
                    slot = nextFreshSlot_++;
                    entityToSlot_.emplace(eid, slot);
                    slotToEntity_[slot] = eid;
                } else {
                    ++stats.droppedDueToCapacity;
                    return;
                }

                // Resolve streamed glTF asset (placeholder while Loading -> real meshId when Ready)
                uint32_t resolvedMeshId = mr.meshId;
                if (assetManager) {
                    auto ait = entityAssets_.find(eid);
                    if (!mr.meshAssetPath.empty()) {
                        if (ait == entityAssets_.end() || ait->second.vfsPath != mr.meshAssetPath) {
                            if (ait != entityAssets_.end() && ait->second.handle.IsValid()) {
                                (void)assetManager->Release(ait->second.handle.id);
                            }
                            auto handle = assetManager->LoadMeshAsync(mr.meshAssetPath,
                                                                      mr.placeholderMeshId);
                            entityAssets_[eid] = {mr.meshAssetPath, handle};
                            ait = entityAssets_.find(eid);
                        }
                        if (ait != entityAssets_.end() && ait->second.handle.IsValid()) {
                            const uint32_t candidate = assetManager->ResolveGpuMeshId(
                                ait->second.handle, mr.placeholderMeshId);
                            resolvedMeshId = candidate;
                            if (assetManager->IsReady(ait->second.handle.id) &&
                                renderer.IsDynamicMeshValid(candidate)) {
                                ++stats.streamedReadyInstances;
                            } else {
                                ++stats.streamedPlaceholderInstances;
                            }
                        }
                    } else if (ait != entityAssets_.end()) {
                        if (ait->second.handle.IsValid()) {
                            (void)assetManager->Release(ait->second.handle.id);
                        }
                        entityAssets_.erase(ait);
                    }
                }

                const Vec3 currPos = tr.worldMatrix.ExtractTranslation();
                const float currScale = tr.worldMatrix.ExtractMaxScale();
                Vec3 pos = currPos;
                float scale = currScale;
                if (tr.hasPrevSnapshot) {
                    const Vec3 prevPos = tr.prevWorldMatrix.ExtractTranslation();
                    const float prevScale = tr.prevWorldMatrix.ExtractMaxScale();
                    pos = Lerp(prevPos, currPos, alpha);
                    scale = Lerp(prevScale, currScale, alpha);
                }

                renderer::DynamicInstanceDesc desc{};
                desc.posX = pos.x;
                desc.posY = pos.y;
                desc.posZ = pos.z;
                desc.radius = std::max(0.01f, mr.localBoundingRadius * std::max(scale, 1e-3f));
                desc.color[0] = mr.color[0];
                desc.color[1] = mr.color[1];
                desc.color[2] = mr.color[2];
                desc.color[3] = 1.0f;
                desc.meshId = resolvedMeshId;
                desc.materialSlot = mr.materialSlot;
                desc.visible = mr.visible;

                auto& cached = slotCache_[slot];
                if (!cached.valid || mr.dirty || !NearlyEqualDesc(cached.desc, desc)) {
                    if (renderer.SyncDynamicInstance(slot, desc)) {
                        cached.desc = desc;
                        cached.valid = true;
                        ++stats.upsertsThisFrame;
                    }
                }
                mr.dirty = false;
                if (desc.visible) {
                    ++stats.activeMeshInstances;
                }
            });
    }

    // 2. Dynamic Light sync (Clustered Forward+ up to 256 lights + legacy PointLight SSBO up to 16)
    scratchClusterLights_.clear();
    scratchPointLights_.clear();
    world.ForEach<TransformComponent, LightComponent>(
        [&](EntityId, const TransformComponent& tr, const LightComponent& lc) {
            if (!lc.enabled || lc.intensity <= 0.0f || lc.range <= 0.0f) return;

            const Vec3 currPos = tr.worldMatrix.ExtractTranslation();
            Vec3 pos = currPos;
            if (tr.hasPrevSnapshot) {
                pos = Lerp(tr.prevWorldMatrix.ExtractTranslation(), currPos, alpha);
            }

            if (scratchClusterLights_.size() < renderer::passes::ClusteredLightPass::kMaxLights) {
                if (lc.kind == LightComponent::Kind::Spot) {
                    // Local -Z forward axis transformed by world matrix column 2
                    const float dx = -tr.worldMatrix.m[8];
                    const float dy = -tr.worldMatrix.m[9];
                    const float dz = -tr.worldMatrix.m[10];
                    scratchClusterLights_.push_back(renderer::passes::ClusterLightGpu::MakeSpot(
                        pos.x, pos.y, pos.z, lc.range, dx, dy, dz, lc.innerConeDeg, lc.outerConeDeg,
                        lc.color[0], lc.color[1], lc.color[2], lc.intensity));
                } else {
                    scratchClusterLights_.push_back(renderer::passes::ClusterLightGpu::MakePoint(
                        pos.x, pos.y, pos.z, lc.range, lc.color[0], lc.color[1], lc.color[2],
                        lc.intensity));
                }
            }

            if (scratchPointLights_.size() < renderer::SceneRenderer::kMaxPointLights) {
                renderer::PointLightGpu pl{};
                pl.posAndRadius[0] = pos.x;
                pl.posAndRadius[1] = pos.y;
                pl.posAndRadius[2] = pos.z;
                pl.posAndRadius[3] = lc.range;
                pl.colorAndIntensity[0] = lc.color[0];
                pl.colorAndIntensity[1] = lc.color[1];
                pl.colorAndIntensity[2] = lc.color[2];
                pl.colorAndIntensity[3] = lc.intensity;
                scratchPointLights_.push_back(pl);
            }
        });

    if (!scratchClusterLights_.empty() || hadLightsLastFrame_) {
        renderer.SetClusterLights(scratchClusterLights_);
        renderer.SetPointLights(scratchPointLights_);
        hadLightsLastFrame_ = !scratchClusterLights_.empty();
    }
    stats.activeLights = static_cast<uint32_t>(scratchClusterLights_.size());

    // 3. Atmosphere & Volumetric Clouds singleton sync (only when dirty)
    world.ForEach<AtmosphereComponent>([&](EntityId, AtmosphereComponent& atmo) {
        if (!atmo.dirty) return;
        (void)renderer.SetAtmosphereEnabled(atmo.enabled);
        (void)renderer.SetVolumetricCloudsEnabled(atmo.enabled && atmo.cloudsEnabled);
        renderer.SetSunAngles(atmo.sunAzimuthDeg, atmo.sunElevationDeg);
        renderer.SetCloudParams(atmo.cloudCoverage, atmo.cloudDensity, atmo.cloudWindSpeed);
        renderer.SetTimeOfDayCycle(atmo.timeOfDayCycle, atmo.timeOfDaySpeed);
        atmo.dirty = false;
    });

    // 4. FFT Physical Ocean singleton sync (only when dirty)
    world.ForEach<OceanComponent>([&](EntityId, OceanComponent& oc) {
        if (!oc.dirty) return;
        (void)renderer.SetOceanEnabled(oc.enabled);
        renderer.SetOceanParams(oc.waterLevel, oc.windSpeed, oc.choppiness, oc.waveAmplitude,
                                oc.turbidity);
        oc.dirty = false;
    });

    // 5. E9: GPU Compute particle emitters & one-shot bursts sync (zero WaitIdle)
    if (particleSystem && renderer.IsParticlesSupported()) {
        particleSystem->BuildFrameEmitters(world, dtSeconds, scratchParticles_);
        renderer.SetParticleEmitters(scratchParticles_);
        const auto pStats = particleSystem->GetStats();
        stats.activeParticleEmitters = pStats.activeEmitters;
        stats.particleSpawnsThisFrame = pStats.totalSpawnsLastFrame;
    }

    // 5B. E14: Interactive Shallow-Water Wake Sources sync (zero WaitIdle)
    if (renderer.IsWaterWakeSupported()) {
        float waterLevel = renderer.GetConfig().oceanWaterLevel;
        world.ForEach<OceanComponent>([&](EntityId, const OceanComponent& oc) {
            if (oc.enabled) waterLevel = oc.waterLevel;
        });

        scratchWakeSources_.clear();
        const float safeDt = std::max(dtSeconds, 1.0e-4f);
        float focusX = renderer.GetCamera().GetPosition().x;
        float focusZ = renderer.GetCamera().GetPosition().z;
        float bestFocusScore = -1.0f;

        world.ForEach<TransformComponent, WaterWakeSourceComponent>(
            [&](EntityId e, const TransformComponent& tr, WaterWakeSourceComponent& wk) {
                if (!wk.active) return;
                const Vec3 currPos = tr.worldMatrix.ExtractTranslation();
                Vec3 vel{0.0f, 0.0f, 0.0f};
                if (const auto* rb = world.TryGet<RigidBodyComponent>(e)) {
                    vel = rb->linearVelocity;
                } else if (const auto* kcc = world.TryGet<CharacterControllerComponent>(e)) {
                    vel = kcc->velocity;
                } else if (wk.hasPrevPos) {
                    vel = (currPos - wk.prevWorldPos) * (1.0f / safeDt);
                }
                wk.prevWorldPos = currPos;
                wk.hasPrevPos = true;

                // Only disturb water when source is close to or submerged at ocean surface
                const float vertClearance = std::max(wk.radius * 2.2f, 1.35f);
                if (std::fabs(currPos.y - waterLevel) > vertClearance) return;

                if (scratchWakeSources_.size() < renderer::passes::WaterWakePass::kMaxSources) {
                    renderer::passes::WaterWakeSourceGpu gpu{};
                    gpu.worldX = currPos.x;
                    gpu.worldZ = currPos.z;
                    gpu.radius = wk.radius;
                    gpu.strength = wk.strength;
                    gpu.velX = std::clamp(vel.x, -24.0f, 24.0f);
                    gpu.velZ = std::clamp(vel.z, -24.0f, 24.0f);
                    gpu.foamIntensity = wk.foamIntensity;
                    gpu.minSpeedThreshold = wk.minSpeedThreshold;
                    scratchWakeSources_.push_back(gpu);

                    const float speedSq = gpu.velX * gpu.velX + gpu.velZ * gpu.velZ;
                    const float score = speedSq * 2.0f + wk.strength * wk.radius;
                    if (score > bestFocusScore) {
                        bestFocusScore = score;
                        focusX = currPos.x;
                        focusZ = currPos.z;
                    }
                }
            });

        renderer.SetWaterWakeSources(scratchWakeSources_, focusX, focusZ);
        stats.activeWakeSources = static_cast<uint32_t>(scratchWakeSources_.size());
    }

    // 5C. E14: Screen-Space Depth-Projected OBB Decals sync & temporary lifetime expiration
    if (renderer.IsDecalsSupported()) {
        scratchDecals_.clear();
        scratchExpiredDecals_.clear();
        const float safeDt = std::max(dtSeconds, 0.0f);

        world.ForEach<TransformComponent, DecalComponent>(
            [&](EntityId e, const TransformComponent& tr, DecalComponent& dc) {
                if (!dc.active) return;
                if (dc.lifetimeSec > 0.0f) {
                    dc.ageSec += safeDt;
                    if (dc.ageSec >= dc.lifetimeSec) {
                        scratchExpiredDecals_.push_back(e);
                        return;
                    }
                }
                if (scratchDecals_.size() >= renderer::passes::DecalPass::kMaxDecals) return;

                float fadeAlpha = 1.0f;
                if (dc.lifetimeSec > 0.0f && dc.fadeOutSec > 1e-4f) {
                    const float remaining = dc.lifetimeSec - dc.ageSec;
                    if (remaining < dc.fadeOutSec) {
                        fadeAlpha = std::clamp(remaining / dc.fadeOutSec, 0.0f, 1.0f);
                    }
                }

                // Extract world translation & orthonormal basis from TransformComponent
                const Vec3 pos = tr.worldMatrix.ExtractTranslation();
                Vec3 rx{tr.worldMatrix.m[0], tr.worldMatrix.m[1], tr.worldMatrix.m[2]};
                Vec3 ry{tr.worldMatrix.m[4], tr.worldMatrix.m[5], tr.worldMatrix.m[6]};
                Vec3 rz{tr.worldMatrix.m[8], tr.worldMatrix.m[9], tr.worldMatrix.m[10]};
                const float lx = std::max(Length(rx), 1e-4f);
                const float ly = std::max(Length(ry), 1e-4f);
                const float lz = std::max(Length(rz), 1e-4f);
                rx = rx * (1.0f / lx);
                ry = ry * (1.0f / ly);
                rz = rz * (1.0f / lz);

                // Full OBB cube size = 2 * extents (unit cube is [-0.5, 0.5]^3)
                const float sx = std::max(dc.extents.x * 2.0f * lx, 0.04f);
                const float sy = std::max(dc.extents.y * 2.0f * ly, 0.04f);
                const float sz = std::max(dc.extents.z * 2.0f * lz, 0.04f);
                const float invSx = 1.0f / sx;
                const float invSy = 1.0f / sy;
                const float invSz = 1.0f / sz;

                renderer::passes::DecalInstanceGpu gpu{};
                // Column-major Model = T * R * S
                gpu.model[0] = rx.x * sx; gpu.model[1] = rx.y * sx; gpu.model[2] = rx.z * sx; gpu.model[3] = 0.0f;
                gpu.model[4] = ry.x * sy; gpu.model[5] = ry.y * sy; gpu.model[6] = ry.z * sy; gpu.model[7] = 0.0f;
                gpu.model[8] = rz.x * sz; gpu.model[9] = rz.y * sz; gpu.model[10] = rz.z * sz; gpu.model[11] = 0.0f;
                gpu.model[12] = pos.x;    gpu.model[13] = pos.y;    gpu.model[14] = pos.z;     gpu.model[15] = 1.0f;

                // Exact analytical InvModel = S^-1 * R^T * T^-1
                gpu.invModel[0] = rx.x * invSx; gpu.invModel[1] = ry.x * invSy; gpu.invModel[2] = rz.x * invSz; gpu.invModel[3] = 0.0f;
                gpu.invModel[4] = rx.y * invSx; gpu.invModel[5] = ry.y * invSy; gpu.invModel[6] = rz.y * invSz; gpu.invModel[7] = 0.0f;
                gpu.invModel[8] = rx.z * invSx; gpu.invModel[9] = ry.z * invSy; gpu.invModel[10] = rz.z * invSz; gpu.invModel[11] = 0.0f;
                gpu.invModel[12] = -Dot(rx, pos) * invSx;
                gpu.invModel[13] = -Dot(ry, pos) * invSy;
                gpu.invModel[14] = -Dot(rz, pos) * invSz;
                gpu.invModel[15] = 1.0f;

                gpu.tintAndAlpha[0] = dc.tintColor[0];
                gpu.tintAndAlpha[1] = dc.tintColor[1];
                gpu.tintAndAlpha[2] = dc.tintColor[2];
                gpu.tintAndAlpha[3] = std::clamp(dc.tintColor[3] * fadeAlpha, 0.0f, 1.0f);
                gpu.typeFadeRough[0] = static_cast<float>(static_cast<uint8_t>(dc.type));
                gpu.typeFadeRough[1] = std::clamp(dc.roughnessOverride, 0.04f, 1.0f);
                gpu.typeFadeRough[2] = dc.ageSec;
                gpu.typeFadeRough[3] = 0.0f;
                scratchDecals_.push_back(gpu);
            });

        for (EntityId expired : scratchExpiredDecals_) {
            world.DestroyEntity(expired);
        }
        renderer.SetDecals(scratchDecals_);
        stats.activeDecals = static_cast<uint32_t>(scratchDecals_.size());
    }

    // 6. Optional primary ECS camera sync
    if (syncPrimaryCamera) {
        bool applied = false;
        world.ForEach<TransformComponent, CameraComponent>(
            [&](EntityId, const TransformComponent& tr, const CameraComponent& cam) {
                if (applied || !cam.primary) return;
                const Vec3 currPos = tr.worldMatrix.ExtractTranslation();
                Vec3 pos = currPos;
                if (tr.hasPrevSnapshot) {
                    pos = Lerp(tr.prevWorldMatrix.ExtractTranslation(), currPos, alpha);
                }
                auto& rc = renderer.GetCamera();
                rc.SetPosition(pos.x, pos.y, pos.z);
                rc.SetAngles(cam.yawRad, cam.pitchRad);
                rc.SetProjection(cam.fovYDeg, cam.nearZ, cam.farZ);
                applied = true;
            });
    }

    return stats;
}

}  // namespace engine::ecs
