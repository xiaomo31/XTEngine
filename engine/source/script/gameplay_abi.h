#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// E7: Versioned pure-C Gameplay Module ABI (Q-06 / T-10)
// Gameplay .so plugins only need this single header (zero linking against libxtengine.a),
// enabling ~120 ms incremental C++ compiles and safe sub-second hot-reload on Android & Linux.
#define XTENGINE_GAMEPLAY_ABI_VERSION 1u

struct XTEngineHostContext;

// Direct POD view of an entity's persistent ScriptBehaviorComponent state
struct XTEngineScriptBehaviorView {
    uint64_t entityPacked;
    const char* entityName;
    const char* scriptClass;
    const char* customData;
    float* paramA;
    float* paramB;
    float* paramC;
    float* elapsedTime;
    uint32_t* tickCount;
    int32_t* stateTag;
    float* stateValue;
};

typedef void (*XTEngineScriptBehaviorVisitorFn)(const struct XTEngineScriptBehaviorView* view,
                                                void* userData);

// Function table provided by the XTEngine host to loaded gameplay .so modules
struct XTEngineGameplayHostApi {
    uint32_t abiVersion;
    uint32_t structSize;
    struct XTEngineHostContext* ctx;

    // Entity lookup & lifecycle
    uint64_t (*findEntityByName)(struct XTEngineHostContext* ctx, const char* name);
    uint64_t (*createEntity)(struct XTEngineHostContext* ctx, const char* name);
    void (*destroyEntity)(struct XTEngineHostContext* ctx, uint64_t entityPacked);
    int32_t (*isAlive)(struct XTEngineHostContext* ctx, uint64_t entityPacked);
    uint32_t (*getAliveEntityCount)(struct XTEngineHostContext* ctx);

    // Fast Transform access
    int32_t (*getPosition)(struct XTEngineHostContext* ctx, uint64_t entityPacked, float outPos[3]);
    int32_t (*setPosition)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                           const float pos[3]);
    int32_t (*getWorldPosition)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                float outPos[3]);
    int32_t (*getScale)(struct XTEngineHostContext* ctx, uint64_t entityPacked, float outScale[3]);
    int32_t (*setScale)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                        const float scale[3]);

    // Fast Mesh & Light & Physics helpers
    int32_t (*setMeshColor)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                            const float rgba[4]);
    int32_t (*setLightColorIntensity)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                      const float rgb[3], float intensity);
    int32_t (*addRigidBodyImpulse)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                   const float impulse[3]);

    // Generic Component Reflection access across the .so boundary
    int32_t (*getReflectedFloat)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                 const char* compName, const char* fieldName, float* outVal);
    int32_t (*setReflectedFloat)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                 const char* compName, const char* fieldName, float val);
    int32_t (*getReflectedBool)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                const char* compName, const char* fieldName, int32_t* outVal);
    int32_t (*setReflectedBool)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                const char* compName, const char* fieldName, int32_t val);
    int32_t (*getReflectedVec3)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                const char* compName, const char* fieldName, float outVec[3]);
    int32_t (*setReflectedVec3)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                const char* compName, const char* fieldName, const float vec[3]);
    int32_t (*setScriptCustomData)(struct XTEngineHostContext* ctx, uint64_t entityPacked,
                                   const char* customData);

    // Iterate all alive & enabled ScriptBehaviorComponent entities
    void (*forEachScriptBehavior)(struct XTEngineHostContext* ctx,
                                  XTEngineScriptBehaviorVisitorFn visitor, void* userData);

    // 3D Spatial Audio & UI feedback
    uint32_t (*playOneShot3D)(struct XTEngineHostContext* ctx, const char* clipName,
                              const float pos[3], float volume, float pitch);
    void (*showToast)(struct XTEngineHostContext* ctx, const char* text, float durationSec,
                      int32_t isWarning);
    void (*logInfo)(struct XTEngineHostContext* ctx, const char* text);

    // E9: GPU Compute particle one-shot burst trigger (check structSize before calling from old v1 .so)
    void (*spawnParticleBurst)(struct XTEngineHostContext* ctx, const float pos[3], uint32_t count,
                               const float rgb[3], float speed, float size, int32_t additive);
};

// Exported vtable returned by XTEngine_GetGameplayModule() inside every gameplay .so
struct XTEngineGameplayModuleVTable {
    uint32_t abiVersion;
    uint32_t moduleVersion;
    const char* moduleName;

    // Lifecycle hooks (return non-zero on success; returning 0 during reload triggers safe rollback)
    int32_t (*onLoad)(const struct XTEngineGameplayHostApi* api, int32_t isHotReload);
    void (*onUnload)(const struct XTEngineGameplayHostApi* api, int32_t isHotReload);

    // Per-tick simulation hooks
    void (*onFixedUpdate)(const struct XTEngineGameplayHostApi* api, float fixedDt);
    void (*onUpdate)(const struct XTEngineGameplayHostApi* api, float dtSeconds);
};

typedef const struct XTEngineGameplayModuleVTable* (*XTEngineGetGameplayModuleFn)(void);

#define XTENGINE_GAMEPLAY_EXPORT_SYMBOL "XTEngine_GetGameplayModule"

#if defined(_WIN32)
#define XTENGINE_GAMEPLAY_API __declspec(dllexport)
#else
#define XTENGINE_GAMEPLAY_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
}
#endif
