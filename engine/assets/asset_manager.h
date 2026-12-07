#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/assets/asset_types.h"
#include "engine/assets/file_watcher.h"
#include "engine/core/job_system.h"
#include "engine/core/vfs.h"
#include "engine/renderer/scene_renderer.h"

namespace engine::assets {

// E2 (ENG-C-06): Two-stage asynchronous streaming asset manager.
// Stage 1 (JobSystem worker threads): disk I/O + glTF/KTX2/HDR/image CPU decoding (zero RHI calls).
// Stage 2 (Main thread PumpMainThreadUploads): frame-budgeted GPU registration + atomic Ready flip,
// with reference-counted GC reclamation and polling FileWatcher hot-reload (zero WaitIdle).
class AssetManager {
public:
    AssetManager() = default;
    ~AssetManager();

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

    void Initialize(JobSystem& jobs, const Vfs& vfs, bool enableHotReload = true);
    void Shutdown(renderer::SceneRenderer* renderer = nullptr);

    // Asynchronous asset requests (deduplicated by AssetId; increments refcount on every call)
    AssetHandle<MeshAsset> LoadMeshAsync(std::string_view vfsPath, uint32_t placeholderMeshId = 0u);
    AssetHandle<TextureAsset> LoadTextureAsync(std::string_view vfsPath, bool srgb = true);
    AssetHandle<EnvironmentAsset> LoadEnvironmentAsync(std::string_view vfsPath);

    // Reference counting
    uint32_t Acquire(AssetId id);
    uint32_t Release(AssetId id);
    uint32_t GetRefCount(AssetId id) const;

    // Non-blocking state & payload queries
    AssetState GetState(AssetId id) const noexcept;
    bool IsReady(AssetId id) const noexcept { return GetState(id) == AssetState::Ready; }
    std::string GetError(AssetId id) const;
    const MeshAsset* TryGetMesh(AssetHandle<MeshAsset> handle) const;
    const TextureAsset* TryGetTexture(AssetHandle<TextureAsset> handle) const;
    const EnvironmentAsset* TryGetEnvironment(AssetHandle<EnvironmentAsset> handle) const;

    // Returns Ready GPU meshId or falls back to placeholderMeshId while Loading/Failed
    uint32_t ResolveGpuMeshId(AssetHandle<MeshAsset> handle,
                              uint32_t fallbackMeshId = 0u) const noexcept;
    uint32_t GetReloadGeneration(AssetId id) const noexcept;

    // Frame-budgeted main-thread upload pump (ENG-C-06: default <= 2.0 ms/frame, zero WaitIdle).
    // Returns number of assets finalized to Ready/Failed during this pump.
    uint32_t PumpMainThreadUploads(renderer::SceneRenderer* renderer, float budgetMs = 2.0f,
                                   uint32_t maxItemsPerPump = 0u);

    // Reclaims refCount==0 assets and unregisters their GPU meshes cleanly (zero WaitIdle)
    uint32_t CollectUnused(renderer::SceneRenderer* renderer);

    // Hot-reload via FileWatcher
    void SetHotReloadEnabled(bool enabled) noexcept { hotReloadEnabled_ = enabled; }
    bool IsHotReloadEnabled() const noexcept { return hotReloadEnabled_; }
    void SetHotReloadPollInterval(float seconds) noexcept {
        fileWatcher_.SetPollInterval(seconds);
    }
    uint32_t PollHotReloads(float dtSeconds, bool forcePoll = false);
    bool ForceReload(AssetId id);

    // Drains all in-flight worker jobs (for deterministic CLI/tests; never call in frame loops)
    bool WaitForAllPending(renderer::SceneRenderer* renderer, uint32_t timeoutMs = 5000u);

    AssetManagerStats GetStats() const;

private:
    struct DecodedPayload {
        AssetId id{};
        AssetKind kind = AssetKind::Mesh;
        bool ok = false;
        bool isHotReload = false;
        std::string errorMessage;

        // Mesh payload
        std::vector<renderer::assets::SceneVertex> meshVertices;
        std::vector<uint32_t> meshIndices;
        uint32_t primitiveCount = 0u;
        float representativeColor[3] = {0.90f, 0.90f, 0.92f};

        // Texture payload
        uint32_t texWidth = 0u;
        uint32_t texHeight = 0u;
        uint32_t texMipCount = 1u;
        bool texSrgb = true;
        bool texCompressed = false;
        rhi::Format texFormat = rhi::Format::RGBA8Unorm;
        std::vector<uint8_t> texRgba8;
        renderer::assets::LoadedKtx2Texture texKtx2;

        // Environment HDR payload
        renderer::assets::LoadedHdrImage envHdr;
    };

    struct Entry {
        AssetId id{};
        AssetKind kind = AssetKind::Mesh;
        std::string vfsPath;
        std::string resolvedPath;
        bool srgb = true;
        std::atomic<AssetState> state{AssetState::Unloaded};
        std::atomic<uint32_t> refCount{0u};
        std::atomic<uint32_t> inFlightJobs{0u};
        std::string lastError;

        std::unique_ptr<MeshAsset> mesh;
        std::unique_ptr<TextureAsset> texture;
        std::unique_ptr<EnvironmentAsset> env;
    };

    void DispatchDecodeJob(Entry& entry, bool isHotReload);
    void RegisterWatchIfEnabled(const std::string& vfsPath, const std::string& resolvedPath,
                                AssetId id);

    JobSystem* jobs_ = nullptr;
    const Vfs* vfs_ = nullptr;
    bool initialized_ = false;
    bool hotReloadEnabled_ = true;

    mutable std::mutex entriesMutex_;
    std::unordered_map<AssetId, std::unique_ptr<Entry>, AssetIdHash> entries_;

    mutable std::mutex readyQueueMutex_;
    std::deque<DecodedPayload> readyQueue_;

    JobSystem::Counter activeJobsCounter_{};
    FileWatcher fileWatcher_{0.25f};

    std::atomic<uint64_t> uploadsCompleted_{0ull};
    std::atomic<uint64_t> hotReloadCount_{0ull};
    std::atomic<uint64_t> gcCollectedCount_{0ull};
    double lastPumpMs_ = 0.0;
};

}  // namespace engine::assets
