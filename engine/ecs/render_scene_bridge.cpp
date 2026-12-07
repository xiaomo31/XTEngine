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
