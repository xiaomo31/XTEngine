#include <cmath>
#include <cstdio>
#include <cstring>

#include "engine/script/gameplay_abi.h"

#ifndef HARBOR_GAMEPLAY_VARIANT
#define HARBOR_GAMEPLAY_VARIANT 1u
#endif

namespace {

struct FixedStepArgs {
    const XTEngineGameplayHostApi* api = nullptr;
    float dt = 0.0f;
    bool hasPlayer = false;
    float playerWorldPos[3]{};
    uint32_t totalCrystals = 0u;
    uint32_t collectedCrystals = 0u;
};

void CountCrystalsVisitor(const XTEngineScriptBehaviorView* v, void* userData) {
    auto* args = static_cast<FixedStepArgs*>(userData);
    if (!args || !v || !v->scriptClass) return;
    if (std::strcmp(v->scriptClass, "SeaCrystalCollectible") == 0) {
        ++args->totalCrystals;
        if (*v->stateTag != 0) ++args->collectedCrystals;
    }
}

void StepScriptBehavior(const XTEngineScriptBehaviorView* v, void* userData) {
    auto* args = static_cast<FixedStepArgs*>(userData);
    if (!args || !args->api || !v || !v->scriptClass) return;
    const auto* api = args->api;

    *v->elapsedTime += args->dt;
    *v->tickCount += 1u;
    const float t = *v->elapsedTime;
    const float pA = *v->paramA;
    const float pB = *v->paramB;
    const float pC = *v->paramC;

    if (std::strcmp(v->scriptClass, "HarborBeaconPulse") == 0) {
        const float wave = 0.5f + 0.5f * std::sin(t * pA + pC);
        *v->stateTag = static_cast<int32_t>(HARBOR_GAMEPLAY_VARIANT);
        *v->stateValue = wave;

        // Variant 1: warm sunset amber <-> cyan harbor lights; Variant 2: vivid emerald <-> violet lighthouse sweep
#if HARBOR_GAMEPLAY_VARIANT == 2
        const float rgb[3] = {0.25f + 0.72f * (1.0f - wave), 0.35f + 0.65f * wave,
                              0.85f + 0.15f * wave};
        const float intensity = 10.0f + 22.0f * wave;
#else
        const float rgb[3] = {1.0f - 0.55f * wave, 0.58f + 0.34f * wave, 0.25f + 0.70f * wave};
        const float intensity = 11.0f + 14.0f * wave;
#endif
        const float rgba[4] = {rgb[0], rgb[1], rgb[2], 1.0f};
        api->setLightColorIntensity(api->ctx, v->entityPacked, rgb, intensity);
        api->setMeshColor(api->ctx, v->entityPacked, rgba);

        // Gentle vertical beacon hover around base y = 1.05m
        float pos[3]{};
        if (api->getPosition(api->ctx, v->entityPacked, pos)) {
            pos[1] = 1.05f + std::sin(t * pA + pC) * pB;
            api->setPosition(api->ctx, v->entityPacked, pos);
        }
    } else if (std::strcmp(v->scriptClass, "OrreryHarmonicDriver") == 0) {
        const float osc = std::sin(t * pA + pC);
        *v->stateTag = static_cast<int32_t>(100u + HARBOR_GAMEPLAY_VARIANT);
        *v->stateValue = osc;

        float pos[3]{};
        if (api->getPosition(api->ctx, v->entityPacked, pos)) {
            pos[1] = 2.55f + osc * pB;
            api->setPosition(api->ctx, v->entityPacked, pos);
        }

        // Cross-component reflection demo: subtly breathe OrreryHum 3D audio pitch with oscillation
        const float pitch = 1.0f + 0.08f * osc;
        api->setReflectedFloat(api->ctx, v->entityPacked, "AudioSourceComponent", "pitch", pitch);
    } else if (std::strcmp(v->scriptClass, "SeaCrystalCollectible") == 0) {
        // E8 Playable Harbor Hunt Collectible:
        //   paramA = hover frequency, paramB = base Y height, paramC = musical chime pitch
        //   stateTag = 0 (active) | 1 (collected), stateValue = pickup animation [0..1]
        float pos[3]{};
        float wpos[3]{};
        const bool hasPos = api->getPosition(api->ctx, v->entityPacked, pos) != 0;
        const bool hasWpos = api->getWorldPosition(api->ctx, v->entityPacked, wpos) != 0;

        if (*v->stateTag == 0) {
            const float phase = pC * 5.0f;
            const float wave = 0.5f + 0.5f * std::sin(t * pA + phase);
            if (hasPos) {
                pos[1] = pB + 0.22f * std::sin(t * pA + phase);
                api->setPosition(api->ctx, v->entityPacked, pos);
            }
            const float sc = 0.44f + 0.06f * wave;
            const float scaleVec[3] = {sc, sc, sc};
            api->setScale(api->ctx, v->entityPacked, scaleVec);

#if HARBOR_GAMEPLAY_VARIANT == 2
            const float rgb[3] = {0.98f, 0.36f + 0.48f * wave, 0.92f};
#else
            const float rgb[3] = {0.22f + 0.45f * wave, 0.96f, 0.78f + 0.22f * (1.0f - wave)};
#endif
            const float rgba[4] = {rgb[0], rgb[1], rgb[2], 1.0f};
            api->setMeshColor(api->ctx, v->entityPacked, rgba);
            api->setLightColorIntensity(api->ctx, v->entityPacked, rgb, 14.0f + 10.0f * wave);

            if (args->hasPlayer && hasWpos) {
                const float dx = wpos[0] - args->playerWorldPos[0];
                const float dy = wpos[1] - args->playerWorldPos[1];
                const float dz = wpos[2] - args->playerWorldPos[2];
                const float distSq = dx * dx + dy * dy + dz * dz;
                if (distSq <= 2.65f * 2.65f) {
                    *v->stateTag = 1;
                    *v->stateValue = 0.0f;
                    ++args->collectedCrystals;
                    const float pitch = (pC > 0.3f) ? pC : 1.0f;
                    api->playOneShot3D(api->ctx, "BuoyBell", wpos, 1.0f, pitch);
                    if (api->structSize >= sizeof(XTEngineGameplayHostApi) &&
                        api->spawnParticleBurst) {
                        const float cyanRgb[3] = {0.32f, 0.98f, 0.88f};
                        api->spawnParticleBurst(api->ctx, wpos, 260u, cyanRgb, 5.2f, 0.14f, 1);
                    }
                    char toast[96]{};
                    if (args->totalCrystals > 0u &&
                        args->collectedCrystals >= args->totalCrystals) {
                        std::snprintf(toast, sizeof(toast),
                                      "ALL %u/%u SEA BEACONS COLLECTED! HARBOR MASTER!",
                                      args->collectedCrystals, args->totalCrystals);
                        api->playOneShot3D(api->ctx, "BuoyBell", wpos, 0.95f, pitch * 1.25f);
                        if (api->structSize >= sizeof(XTEngineGameplayHostApi) &&
                            api->spawnParticleBurst) {
                            const float goldRgb[3] = {1.0f, 0.86f, 0.30f};
                            api->spawnParticleBurst(api->ctx, wpos, 420u, goldRgb, 6.8f, 0.18f, 1);
                        }
                    } else {
                        std::snprintf(toast, sizeof(toast), "SEA BEACON COLLECTED (%u/%u)!",
                                      args->collectedCrystals,
                                      args->totalCrystals > 0u ? args->totalCrystals : 5u);
                    }
                    api->showToast(api->ctx, toast, 2.8f, 0);
                }
            }
        } else {
            // Smooth celebratory rise + shrink fadeout once collected
            if (*v->stateValue < 1.0f) {
                *v->stateValue = std::fmin(1.0f, *v->stateValue + args->dt * 2.4f);
                const float k = 1.0f - *v->stateValue;
                if (hasPos) {
                    pos[1] += args->dt * 2.6f;
                    api->setPosition(api->ctx, v->entityPacked, pos);
                }
                const float sc = std::fmax(0.02f, 0.48f * k);
                const float scaleVec[3] = {sc, sc, sc};
                api->setScale(api->ctx, v->entityPacked, scaleVec);
                const float rgb[3] = {1.0f, 0.94f, 0.55f};
                api->setLightColorIntensity(api->ctx, v->entityPacked, rgb, 18.0f * k);
                if (*v->stateValue >= 1.0f) {
                    api->setReflectedBool(api->ctx, v->entityPacked, "MeshRendererComponent",
                                          "visible", 0);
                    api->setReflectedBool(api->ctx, v->entityPacked, "LightComponent", "enabled",
                                          0);
                }
            }
        }
    }
}

int32_t OnLoad(const XTEngineGameplayHostApi* api, int32_t isHotReload) {
    if (!api) return 0;
    if (isHotReload) {
        api->logInfo(api->ctx, "HarborGameplay module hot-reloaded with world state preserved!");
    }
    return 1;
}

void OnUnload(const XTEngineGameplayHostApi* api, int32_t isHotReload) {
    if (api && isHotReload) {
        api->logInfo(api->ctx, "HarborGameplay preparing for transactional hot-reload...");
    }
}

void OnFixedUpdate(const XTEngineGameplayHostApi* api, float fixedDt) {
    if (!api || !api->forEachScriptBehavior) return;
    FixedStepArgs args{};
    args.api = api;
    args.dt = fixedDt;

    const uint64_t player = api->findEntityByName(api->ctx, "PlayerCharacter");
    if (player != 0xFFFFFFFFull && api->isAlive(api->ctx, player)) {
        args.hasPlayer = api->getWorldPosition(api->ctx, player, args.playerWorldPos) != 0;
    }

    api->forEachScriptBehavior(api->ctx, &CountCrystalsVisitor, &args);
    api->forEachScriptBehavior(api->ctx, &StepScriptBehavior, &args);
}

void OnUpdate(const XTEngineGameplayHostApi*, float) {}

const XTEngineGameplayModuleVTable kModuleVTable = {
    XTENGINE_GAMEPLAY_ABI_VERSION,
    HARBOR_GAMEPLAY_VARIANT,
    "HarborGameplay",
    &OnLoad,
    &OnUnload,
    &OnFixedUpdate,
    &OnUpdate,
};

}  // namespace

extern "C" XTENGINE_GAMEPLAY_API const XTEngineGameplayModuleVTable*
XTEngine_GetGameplayModule(void) {
    return &kModuleVTable;
}
