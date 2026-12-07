#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/assets/file_watcher.h"
#include "engine/ecs/world.h"
#include "engine/script/gameplay_abi.h"

namespace engine::audio {
class AudioEngine;
}
namespace engine::vfx {
class ParticleSystem;
}
namespace renderer::ui {
class DebugUiContext;
}

namespace engine::script {

struct HotReloadStats {
    bool loaded = false;
    bool watching = false;
    std::string sourcePath;
    std::string moduleName;
    uint32_t moduleVersion = 0u;
    uint32_t reloadCount = 0u;
    uint32_t failedReloadCount = 0u;
    uint32_t activeScriptEntities = 0u;
    float lastReloadMs = 0.0f;
    std::string lastError;
};

// E7: Dynamic C++ Gameplay Module (.so) Hot-Reload Manager (Q-06 / T-10)
//  - Shadow-copies .so before dlopen to avoid inode/path caching and in-place overwrite SIGBUS
//  - Transactional reload: validates candidate ABI/symbols BEFORE unloading live module
//  - Captures World .scene.json before unload & restores cleanly after swap (zero dangling pointers)
//  - Automatic rollback to last known-good .so + world snapshot on corrupt binary / ABI mismatch / onLoad error
class HotReloadManager {
public:
    HotReloadManager() = default;
    ~HotReloadManager();

    HotReloadManager(const HotReloadManager&) = delete;
    HotReloadManager& operator=(const HotReloadManager&) = delete;

    void SetShadowDirectory(std::string dir) { shadowDir_ = std::move(dir); }
    void SetParticleSystem(vfx::ParticleSystem* particles) noexcept { particles_ = particles; }
    void SetPollInterval(float seconds) noexcept { pollIntervalSec_ = seconds; }
    void SetWorldRestoredCallback(std::function<void(ecs::World&)> cb) {
        onWorldRestored_ = std::move(cb);
    }

    // Loads a gameplay .so module and starts watching it for sub-second hot-reloads
    bool LoadModule(const std::string& soPath, ecs::World& world,
                    audio::AudioEngine* audio = nullptr,
                    renderer::ui::DebugUiContext* ui = nullptr);

    // Unloads the active gameplay module cleanly and removes temporary shadow copies
    void UnloadModule(ecs::World* world = nullptr, audio::AudioEngine* audio = nullptr,
                      renderer::ui::DebugUiContext* ui = nullptr);

    // Polls FileWatcher; if source .so changed, performs transactional hot-reload with world-state preservation
    bool PollAndReload(float dtSeconds, ecs::World& world, audio::AudioEngine* audio = nullptr,
                       renderer::ui::DebugUiContext* ui = nullptr);

    // Explicitly forces a transactional hot-reload from the current sourcePath
    bool ForceReload(ecs::World& world, audio::AudioEngine* audio = nullptr,
                     renderer::ui::DebugUiContext* ui = nullptr);

    // Invokes loaded module's simulation hooks (safe no-op if no module is loaded)
    void FixedUpdate(ecs::World& world, float fixedDt, audio::AudioEngine* audio = nullptr,
                     renderer::ui::DebugUiContext* ui = nullptr);
    void Update(ecs::World& world, float dtSeconds, audio::AudioEngine* audio = nullptr,
                renderer::ui::DebugUiContext* ui = nullptr);

    bool IsLoaded() const noexcept { return activeHandle_ != nullptr && activeVtable_ != nullptr; }
    HotReloadStats GetStats(const ecs::World* world = nullptr) const;

private:
    bool ReloadInternal(ecs::World& world, audio::AudioEngine* audio,
                        renderer::ui::DebugUiContext* ui, bool isHotReload);
    static void CleanupShadowFile(const std::string& path) noexcept;

    std::string sourcePath_;
    std::string shadowDir_ = "build/.hotreload";
    std::string activeShadowPath_;
    void* activeHandle_ = nullptr;
    const XTEngineGameplayModuleVTable* activeVtable_ = nullptr;

    assets::FileWatcher watcher_{};
    float pollIntervalSec_ = 0.25f;
    float pollAccumSec_ = 0.0f;
    bool pendingReload_ = false;
    uint32_t shadowGen_ = 0u;
    uint32_t reloadCount_ = 0u;
    uint32_t failedReloadCount_ = 0u;
    float lastReloadMs_ = 0.0f;
    std::string lastError_;
    vfx::ParticleSystem* particles_ = nullptr;

    std::function<void(ecs::World&)> onWorldRestored_;
};

}  // namespace engine::script
