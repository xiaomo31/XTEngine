#include <cmath>
#include <cstring>

#include "engine/script/gameplay_abi.h"

#ifndef HARBOR_GAMEPLAY_VARIANT
#define HARBOR_GAMEPLAY_VARIANT 1u
#endif

namespace {

struct FixedStepArgs {
    const XTEngineGameplayHostApi* api = nullptr;
    float dt = 0.0f;
};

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
    FixedStepArgs args{api, fixedDt};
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
