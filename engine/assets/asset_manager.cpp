#include "engine/assets/asset_manager.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

#include "engine/renderer/assets/gltf_loader.h"

namespace engine::assets {

namespace {

std::string ToLowerExt(std::string_view path) {
    const size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos) return {};
    std::string ext(path.substr(dot));
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return ext;
}

bool ReadFileBytes(const std::string& physicalPath, std::vector<uint8_t>& out) {
    std::ifstream ifs(physicalPath, std::ios::in | std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    const auto sz = ifs.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(out.data()), sz);
    return ifs.good() || ifs.eof();
}

}  // namespace

AssetManager::~AssetManager() { Shutdown(nullptr); }

void AssetManager::Initialize(JobSystem& jobs, const Vfs& vfs, bool enableHotReload) {
    Shutdown(nullptr);
    jobs_ = &jobs;
    vfs_ = &vfs;
    hotReloadEnabled_ = enableHotReload;
    initialized_ = true;
}

void AssetManager::Shutdown(renderer::SceneRenderer* renderer) {
    if (!initialized_) return;

    if (jobs_ && jobs_->IsInitialized()) {
        jobs_->Wait(activeJobsCounter_);
    }
    fileWatcher_.Clear();

    {
        std::lock_guard<std::mutex> lock(readyQueueMutex_);
        readyQueue_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(entriesMutex_);
        if (renderer && renderer->IsDynamicEntityPoolActive()) {
            for (auto& [_, entry] : entries_) {
                if (entry->mesh &&
                    entry->mesh->gpuMeshId != renderer::SceneRenderer::kInvalidDynamicMeshId &&
                    entry->mesh->gpuMeshId >= 4u) {
                    (void)renderer->UnregisterDynamicMesh(entry->mesh->gpuMeshId);
                    entry->mesh->gpuMeshId = renderer::SceneRenderer::kInvalidDynamicMeshId;
                }
            }
        }
        entries_.clear();
    }

    initialized_ = false;
    jobs_ = nullptr;
    vfs_ = nullptr;
}

void AssetManager::RegisterWatchIfEnabled(const std::string& vfsPath,
                                          const std::string& resolvedPath, AssetId id) {
    if (!hotReloadEnabled_ || resolvedPath.empty()) return;
    fileWatcher_.Watch(vfsPath, resolvedPath, [this, id](const std::string&, const std::string&) {
        (void)ForceReload(id);
    });
}

void AssetManager::DispatchDecodeJob(Entry& entry, bool isHotReload) {
    const AssetId id = entry.id;
    const AssetKind kind = entry.kind;
    const std::string vfsPath = entry.vfsPath;
    const std::string resolvedPath = entry.resolvedPath;
    const bool srgb = entry.srgb;

    entry.inFlightJobs.fetch_add(1u, std::memory_order_acq_rel);
    if (!isHotReload) {
        entry.state.store(AssetState::Loading, std::memory_order_release);
    }

    auto work = [this, id, kind, vfsPath, resolvedPath, srgb, isHotReload]() {
        DecodedPayload payload{};
        payload.id = id;
        payload.kind = kind;
        payload.isHotReload = isHotReload;

        std::vector<uint8_t> rawBytes;
        const bool readViaVfs = (vfs_ != nullptr);
        const bool hasBytes = readViaVfs ? vfs_->ReadBinary(vfsPath, rawBytes)
                                         : ReadFileBytes(resolvedPath, rawBytes);

        if (!hasBytes || rawBytes.empty()) {
            payload.ok = false;
            payload.errorMessage = "Failed to read asset bytes via VFS: " + vfsPath;
        } else if (kind == AssetKind::Mesh) {
            renderer::assets::LoadedSceneAsset gltf{};
            const std::string baseDir = std::filesystem::path(resolvedPath).parent_path().string();
            const rhi::Result r = renderer::assets::LoadGltfFromMemory(rawBytes, baseDir, gltf);
            if (!r.ok() || gltf.primitives.empty() || gltf.vertices.empty() ||
                gltf.indices.empty()) {
                payload.ok = false;
                payload.errorMessage = r.ok() ? "glTF has no triangle geometry" : r.message;
            } else {
                // Reconstruct unified model-space vertices across all glTF primitives
                // (each primitive's vertices were normalized around its own worldBound by gltf_loader)
                payload.meshVertices.reserve(gltf.vertices.size());
                payload.meshIndices.reserve(gltf.indices.size());
                for (const auto& prim : gltf.primitives) {
                    const uint32_t baseVert = static_cast<uint32_t>(payload.meshVertices.size());
                    const float br = std::max(prim.worldBound.radius, 1e-4f);
                    for (uint32_t v = 0; v < prim.vertexCount; ++v) {
                        renderer::assets::SceneVertex sv = gltf.vertices[prim.firstVertex + v];
                        sv.px = sv.px * br + prim.worldBound.cx;
                        sv.py = sv.py * br + prim.worldBound.cy;
                        sv.pz = sv.pz * br + prim.worldBound.cz;
                        payload.meshVertices.push_back(sv);
                    }
                    for (uint32_t i = 0; i < prim.indexCount; ++i) {
                        payload.meshIndices.push_back(baseVert + gltf.indices[prim.firstIndex + i]);
                    }
                }
                payload.primitiveCount = static_cast<uint32_t>(gltf.primitives.size());
                if (!gltf.materials.empty()) {
                    payload.representativeColor[0] = gltf.materials[0].baseColorFactor[0];
                    payload.representativeColor[1] = gltf.materials[0].baseColorFactor[1];
                    payload.representativeColor[2] = gltf.materials[0].baseColorFactor[2];
                }
                payload.ok = !payload.meshVertices.empty() && !payload.meshIndices.empty();
            }
        } else if (kind == AssetKind::Texture) {
            payload.texSrgb = srgb;
            const std::string ext = ToLowerExt(vfsPath);
            if (ext == ".ktx2") {
                const rhi::Result r =
                    renderer::assets::LoadKtx2FromMemory(rawBytes, payload.texKtx2);
                if (r.ok() && !payload.texKtx2.mipLevels.empty()) {
                    payload.ok = true;
                    payload.texWidth = payload.texKtx2.width;
                    payload.texHeight = payload.texKtx2.height;
                    payload.texMipCount = static_cast<uint32_t>(payload.texKtx2.mipLevels.size());
                    payload.texCompressed = payload.texKtx2.isCompressed;
                    payload.texFormat = payload.texKtx2.format;
                } else {
                    payload.ok = false;
                    payload.errorMessage = r.ok() ? "Empty KTX2 texture" : r.message;
                }
            } else {
                renderer::assets::LoadedTexture decoded{};
                const rhi::Result r = renderer::assets::DecodeImageBytes(rawBytes, decoded);
                if (r.ok() && decoded.width > 0u && decoded.height > 0u) {
                    payload.ok = true;
                    payload.texWidth = decoded.width;
                    payload.texHeight = decoded.height;
                    payload.texMipCount = 1u;
                    payload.texCompressed = false;
                    payload.texFormat =
                        srgb ? rhi::Format::RGBA8UnormSrgb : rhi::Format::RGBA8Unorm;
                    payload.texRgba8 = std::move(decoded.rgba8);
                } else {
                    payload.ok = false;
                    payload.errorMessage = r.ok() ? "Decoded empty image" : r.message;
                }
            }
        } else if (kind == AssetKind::EnvironmentHdr) {
            const rhi::Result r =
                renderer::assets::LoadRadianceHdrFromMemory(rawBytes, payload.envHdr);
            if (r.ok() && payload.envHdr.width > 0u && payload.envHdr.height > 0u) {
                payload.ok = true;
            } else {
                payload.ok = false;
                payload.errorMessage = r.ok() ? "Empty HDR image" : r.message;
            }
        }

        {
            std::lock_guard<std::mutex> lock(readyQueueMutex_);
            readyQueue_.push_back(std::move(payload));
        }

        {
            std::lock_guard<std::mutex> lock(entriesMutex_);
            auto it = entries_.find(id);
            if (it != entries_.end()) {
                it->second->inFlightJobs.fetch_sub(1u, std::memory_order_acq_rel);
            }
        }
    };

    if (jobs_ && jobs_->IsInitialized()) {
        jobs_->Submit(std::move(work), &activeJobsCounter_);
    } else {
        work();
    }
}

AssetHandle<MeshAsset> AssetManager::LoadMeshAsync(std::string_view vfsPath,
                                                   uint32_t placeholderMeshId) {
    if (!initialized_ || vfsPath.empty()) return {};
    const std::string pathStr(vfsPath);
    const AssetId id = AssetId::FromPath("mesh:" + pathStr);
    const std::string resolved = vfs_ ? vfs_->ResolvePath(pathStr) : pathStr;

    bool shouldDispatch = false;
    bool shouldWatch = false;
    Entry* entryPtr = nullptr;

    {
        std::lock_guard<std::mutex> lock(entriesMutex_);
        auto it = entries_.find(id);
        if (it != entries_.end()) {
            it->second->refCount.fetch_add(1u, std::memory_order_acq_rel);
            return AssetHandle<MeshAsset>{id};
        }
        auto entry = std::make_unique<Entry>();
        entry->id = id;
        entry->kind = AssetKind::Mesh;
        entry->vfsPath = pathStr;
        entry->resolvedPath = resolved;
        entry->refCount.store(1u, std::memory_order_release);
        entry->mesh = std::make_unique<MeshAsset>();
        entry->mesh->id = id;
        entry->mesh->vfsPath = pathStr;
        entry->mesh->placeholderMeshId = placeholderMeshId;
        entry->mesh->gpuMeshId = renderer::SceneRenderer::kInvalidDynamicMeshId;
        entryPtr = entry.get();
        entries_.emplace(id, std::move(entry));
        shouldDispatch = true;
        shouldWatch = true;
    }

    if (shouldWatch) {
        RegisterWatchIfEnabled("mesh:" + pathStr, resolved, id);
    }
    if (shouldDispatch && entryPtr) {
        DispatchDecodeJob(*entryPtr, false);
    }
    return AssetHandle<MeshAsset>{id};
}

AssetHandle<TextureAsset> AssetManager::LoadTextureAsync(std::string_view vfsPath, bool srgb) {
    if (!initialized_ || vfsPath.empty()) return {};
    const std::string pathStr(vfsPath);
    const AssetId id = AssetId::FromPath((srgb ? "tex_srgb:" : "tex_lin:") + pathStr);
    const std::string resolved = vfs_ ? vfs_->ResolvePath(pathStr) : pathStr;

    Entry* entryPtr = nullptr;
    {
        std::lock_guard<std::mutex> lock(entriesMutex_);
        auto it = entries_.find(id);
        if (it != entries_.end()) {
            it->second->refCount.fetch_add(1u, std::memory_order_acq_rel);
            return AssetHandle<TextureAsset>{id};
        }
        auto entry = std::make_unique<Entry>();
        entry->id = id;
        entry->kind = AssetKind::Texture;
        entry->vfsPath = pathStr;
        entry->resolvedPath = resolved;
        entry->srgb = srgb;
        entry->refCount.store(1u, std::memory_order_release);
        entry->texture = std::make_unique<TextureAsset>();
        entry->texture->id = id;
        entry->texture->vfsPath = pathStr;
        entry->texture->srgb = srgb;
        entryPtr = entry.get();
        entries_.emplace(id, std::move(entry));
    }

    RegisterWatchIfEnabled("tex:" + pathStr, resolved, id);
    if (entryPtr) {
        DispatchDecodeJob(*entryPtr, false);
    }
    return AssetHandle<TextureAsset>{id};
}

AssetHandle<EnvironmentAsset> AssetManager::LoadEnvironmentAsync(std::string_view vfsPath) {
    if (!initialized_ || vfsPath.empty()) return {};
    const std::string pathStr(vfsPath);
    const AssetId id = AssetId::FromPath("env:" + pathStr);
    const std::string resolved = vfs_ ? vfs_->ResolvePath(pathStr) : pathStr;

    Entry* entryPtr = nullptr;
    {
        std::lock_guard<std::mutex> lock(entriesMutex_);
        auto it = entries_.find(id);
        if (it != entries_.end()) {
            it->second->refCount.fetch_add(1u, std::memory_order_acq_rel);
            return AssetHandle<EnvironmentAsset>{id};
        }
        auto entry = std::make_unique<Entry>();
        entry->id = id;
        entry->kind = AssetKind::EnvironmentHdr;
        entry->vfsPath = pathStr;
        entry->resolvedPath = resolved;
        entry->refCount.store(1u, std::memory_order_release);
        entry->env = std::make_unique<EnvironmentAsset>();
        entry->env->id = id;
        entry->env->vfsPath = pathStr;
        entryPtr = entry.get();
        entries_.emplace(id, std::move(entry));
    }

    RegisterWatchIfEnabled("env:" + pathStr, resolved, id);
    if (entryPtr) {
        DispatchDecodeJob(*entryPtr, false);
    }
    return AssetHandle<EnvironmentAsset>{id};
}

uint32_t AssetManager::Acquire(AssetId id) {
    if (!id.IsValid()) return 0u;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(id);
    if (it == entries_.end()) return 0u;
    return it->second->refCount.fetch_add(1u, std::memory_order_acq_rel) + 1u;
}

uint32_t AssetManager::Release(AssetId id) {
    if (!id.IsValid()) return 0u;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(id);
    if (it == entries_.end()) return 0u;
    uint32_t cur = it->second->refCount.load(std::memory_order_acquire);
    while (cur > 0u) {
        if (it->second->refCount.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel)) {
            return cur - 1u;
        }
    }
    return 0u;
}

uint32_t AssetManager::GetRefCount(AssetId id) const {
    if (!id.IsValid()) return 0u;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(id);
    return (it != entries_.end()) ? it->second->refCount.load(std::memory_order_acquire) : 0u;
}

AssetState AssetManager::GetState(AssetId id) const noexcept {
    if (!id.IsValid()) return AssetState::Unloaded;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(id);
    return (it != entries_.end()) ? it->second->state.load(std::memory_order_acquire)
                                  : AssetState::Unloaded;
}

std::string AssetManager::GetError(AssetId id) const {
    if (!id.IsValid()) return {};
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(id);
    return (it != entries_.end()) ? it->second->lastError : std::string{};
}

const MeshAsset* AssetManager::TryGetMesh(AssetHandle<MeshAsset> handle) const {
    if (!handle.IsValid()) return nullptr;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(handle.id);
    if (it == entries_.end() || it->second->kind != AssetKind::Mesh) return nullptr;
    if (it->second->state.load(std::memory_order_acquire) != AssetState::Ready) return nullptr;
    return it->second->mesh.get();
}

const TextureAsset* AssetManager::TryGetTexture(AssetHandle<TextureAsset> handle) const {
    if (!handle.IsValid()) return nullptr;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(handle.id);
    if (it == entries_.end() || it->second->kind != AssetKind::Texture) return nullptr;
    if (it->second->state.load(std::memory_order_acquire) != AssetState::Ready) return nullptr;
    return it->second->texture.get();
}

const EnvironmentAsset* AssetManager::TryGetEnvironment(
    AssetHandle<EnvironmentAsset> handle) const {
    if (!handle.IsValid()) return nullptr;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(handle.id);
    if (it == entries_.end() || it->second->kind != AssetKind::EnvironmentHdr) return nullptr;
    if (it->second->state.load(std::memory_order_acquire) != AssetState::Ready) return nullptr;
    return it->second->env.get();
}

uint32_t AssetManager::ResolveGpuMeshId(AssetHandle<MeshAsset> handle,
                                        uint32_t fallbackMeshId) const noexcept {
    if (!handle.IsValid()) return fallbackMeshId;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(handle.id);
    if (it == entries_.end() || it->second->kind != AssetKind::Mesh || !it->second->mesh) {
        return fallbackMeshId;
    }
    if (it->second->state.load(std::memory_order_acquire) == AssetState::Ready &&
        it->second->mesh->gpuMeshId != renderer::SceneRenderer::kInvalidDynamicMeshId) {
        return it->second->mesh->gpuMeshId;
    }
    return it->second->mesh->placeholderMeshId != 0u ? it->second->mesh->placeholderMeshId
                                                     : fallbackMeshId;
}

uint32_t AssetManager::GetReloadGeneration(AssetId id) const noexcept {
    if (!id.IsValid()) return 0u;
    std::lock_guard<std::mutex> lock(entriesMutex_);
    auto it = entries_.find(id);
    if (it == entries_.end()) return 0u;
    if (it->second->mesh) return it->second->mesh->reloadGeneration;
    if (it->second->texture) return it->second->texture->reloadGeneration;
    if (it->second->env) return it->second->env->reloadGeneration;
    return 0u;
}

uint32_t AssetManager::PumpMainThreadUploads(renderer::SceneRenderer* renderer, float budgetMs,
                                             uint32_t maxItemsPerPump) {
    const auto startTime = std::chrono::steady_clock::now();
    uint32_t processed = 0u;
    const double budgetLimit = std::max(0.05, static_cast<double>(budgetMs));

    while (true) {
        if (maxItemsPerPump > 0u && processed >= maxItemsPerPump) break;
        if (processed > 0u) {
            const double elapsedMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                          startTime)
                    .count();
            if (elapsedMs >= budgetLimit) break;
        }

        DecodedPayload payload{};
        {
            std::lock_guard<std::mutex> lock(readyQueueMutex_);
            if (readyQueue_.empty()) break;
            payload = std::move(readyQueue_.front());
            readyQueue_.pop_front();
        }

        std::lock_guard<std::mutex> lock(entriesMutex_);
        auto it = entries_.find(payload.id);
        if (it == entries_.end()) {
            // Asset was collected while in flight; drop payload cleanly
            continue;
        }
        Entry& entry = *it->second;

        if (!payload.ok) {
            entry.lastError = payload.errorMessage;
            // On hot-reload failure keep previously Ready asset alive so viewport never breaks
            if (!payload.isHotReload) {
                entry.state.store(AssetState::Failed, std::memory_order_release);
            }
            ++processed;
            continue;
        }

        if (payload.kind == AssetKind::Mesh && entry.mesh) {
            uint32_t newGpuId = renderer::SceneRenderer::kInvalidDynamicMeshId;
            if (renderer && renderer->IsDynamicEntityPoolActive()) {
                const uint32_t oldGpuId = entry.mesh->gpuMeshId;
                newGpuId = renderer->RegisterDynamicMesh(payload.meshVertices, payload.meshIndices,
                                                         true);
                if (newGpuId == renderer::SceneRenderer::kInvalidDynamicMeshId) {
                    entry.lastError = "Dynamic mesh mega-buffer capacity exhausted";
                    if (!payload.isHotReload) {
                        entry.state.store(AssetState::Failed, std::memory_order_release);
                    }
                    ++processed;
                    continue;
                }
                if (oldGpuId != renderer::SceneRenderer::kInvalidDynamicMeshId && oldGpuId >= 4u) {
                    (void)renderer->UnregisterDynamicMesh(oldGpuId);
                }
            }
            entry.mesh->gpuMeshId = newGpuId;
            entry.mesh->vertexCount = static_cast<uint32_t>(payload.meshVertices.size());
            entry.mesh->indexCount = static_cast<uint32_t>(payload.meshIndices.size());
            entry.mesh->primitiveCount = payload.primitiveCount;
            entry.mesh->representativeColor[0] = payload.representativeColor[0];
            entry.mesh->representativeColor[1] = payload.representativeColor[1];
            entry.mesh->representativeColor[2] = payload.representativeColor[2];
            entry.mesh->gpuBytes =
                payload.meshVertices.size() * sizeof(renderer::assets::SceneVertex) +
                payload.meshIndices.size() * sizeof(uint32_t);
            ++entry.mesh->reloadGeneration;
            entry.lastError.clear();
            entry.state.store(AssetState::Ready, std::memory_order_release);
        } else if (payload.kind == AssetKind::Texture && entry.texture) {
            entry.texture->width = payload.texWidth;
            entry.texture->height = payload.texHeight;
            entry.texture->mipCount = payload.texMipCount;
            entry.texture->srgb = payload.texSrgb;
            entry.texture->isCompressed = payload.texCompressed;
            entry.texture->format = payload.texFormat;
            entry.texture->rgba8 = std::move(payload.texRgba8);
            entry.texture->ktx2 = std::move(payload.texKtx2);
            uint64_t bytes = entry.texture->rgba8.size();
            for (const auto& mip : entry.texture->ktx2.mipLevels) bytes += mip.data.size();
            entry.texture->cpuBytes = bytes;
            ++entry.texture->reloadGeneration;
            entry.lastError.clear();
            entry.state.store(AssetState::Ready, std::memory_order_release);
        } else if (payload.kind == AssetKind::EnvironmentHdr && entry.env) {
            entry.env->hdr = std::move(payload.envHdr);
            entry.env->cpuBytes = entry.env->hdr.rgba32f.size() * sizeof(float);
            ++entry.env->reloadGeneration;
            entry.lastError.clear();
            entry.state.store(AssetState::Ready, std::memory_order_release);
        }

        uploadsCompleted_.fetch_add(1ull, std::memory_order_relaxed);
        if (payload.isHotReload) {
            hotReloadCount_.fetch_add(1ull, std::memory_order_relaxed);
        }
        ++processed;
    }

    lastPumpMs_ =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime)
            .count();
    return processed;
}

uint32_t AssetManager::CollectUnused(renderer::SceneRenderer* renderer) {
    std::vector<std::string> unwatchKeys;
    uint32_t collected = 0u;

    {
        std::lock_guard<std::mutex> lock(entriesMutex_);
        for (auto it = entries_.begin(); it != entries_.end();) {
            Entry& e = *it->second;
            if (e.refCount.load(std::memory_order_acquire) == 0u &&
                e.inFlightJobs.load(std::memory_order_acquire) == 0u) {
                if (e.mesh && renderer && renderer->IsDynamicEntityPoolActive() &&
                    e.mesh->gpuMeshId != renderer::SceneRenderer::kInvalidDynamicMeshId &&
                    e.mesh->gpuMeshId >= 4u) {
                    (void)renderer->UnregisterDynamicMesh(e.mesh->gpuMeshId);
                }
                const char* prefix =
                    (e.kind == AssetKind::Mesh)
                        ? "mesh:"
                        : ((e.kind == AssetKind::Texture) ? "tex:" : "env:");
                unwatchKeys.push_back(std::string(prefix) + e.vfsPath);
                it = entries_.erase(it);
                ++collected;
            } else {
                ++it;
            }
        }
    }

    for (const auto& k : unwatchKeys) {
        fileWatcher_.Unwatch(k);
    }
    if (collected > 0u) {
        gcCollectedCount_.fetch_add(collected, std::memory_order_relaxed);
    }
    return collected;
}

uint32_t AssetManager::PollHotReloads(float dtSeconds, bool forcePoll) {
    if (!initialized_ || !hotReloadEnabled_) return 0u;
    return fileWatcher_.Poll(dtSeconds, forcePoll);
}

bool AssetManager::ForceReload(AssetId id) {
    if (!initialized_ || !id.IsValid()) return false;
    Entry* entryPtr = nullptr;
    {
        std::lock_guard<std::mutex> lock(entriesMutex_);
        auto it = entries_.find(id);
        if (it == entries_.end()) return false;
        if (it->second->inFlightJobs.load(std::memory_order_acquire) > 0u) return false;
        entryPtr = it->second.get();
    }
    if (!entryPtr) return false;
    DispatchDecodeJob(*entryPtr, true);
    return true;
}

bool AssetManager::WaitForAllPending(renderer::SceneRenderer* renderer, uint32_t timeoutMs) {
    if (!initialized_) return true;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (true) {
        if (jobs_ && jobs_->IsInitialized() &&
            activeJobsCounter_.remaining.load(std::memory_order_acquire) > 0u) {
            jobs_->Wait(activeJobsCounter_);
        }
        (void)PumpMainThreadUploads(renderer, 50.0f);
        bool done = (activeJobsCounter_.remaining.load(std::memory_order_acquire) == 0u);
        {
            std::lock_guard<std::mutex> lock(readyQueueMutex_);
            if (!readyQueue_.empty()) done = false;
        }
        if (done) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

AssetManagerStats AssetManager::GetStats() const {
    AssetManagerStats st{};
    {
        std::lock_guard<std::mutex> lock(entriesMutex_);
        st.totalRegistered = static_cast<uint32_t>(entries_.size());
        for (const auto& [_, entry] : entries_) {
            const AssetState s = entry->state.load(std::memory_order_acquire);
            if (s == AssetState::Loading) ++st.loadingCount;
            else if (s == AssetState::Ready) ++st.readyCount;
            else if (s == AssetState::Failed) ++st.failedCount;

            if (entry->mesh && s == AssetState::Ready) {
                st.totalGpuMeshBytes += entry->mesh->gpuBytes;
            }
            if (entry->texture && s == AssetState::Ready) {
                st.totalCpuAssetBytes += entry->texture->cpuBytes;
            }
            if (entry->env && s == AssetState::Ready) {
                st.totalCpuAssetBytes += entry->env->cpuBytes;
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(readyQueueMutex_);
        st.pendingUploadQueue = static_cast<uint32_t>(readyQueue_.size());
    }
    st.uploadsCompleted = uploadsCompleted_.load(std::memory_order_relaxed);
    st.hotReloadCount = hotReloadCount_.load(std::memory_order_relaxed);
    st.gcCollectedCount = gcCollectedCount_.load(std::memory_order_relaxed);
    st.lastPumpMs = lastPumpMs_;
    return st;
}

}  // namespace engine::assets
