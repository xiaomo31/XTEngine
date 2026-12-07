#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/renderer/assets/hdr_loader.h"
#include "engine/renderer/assets/ktx2_loader.h"
#include "engine/renderer/assets/meshlet_builder.h"

namespace engine::assets {

// E2: 128-bit deterministic UUID derived from canonical VFS path
struct AssetId {
    uint64_t hi = 0ull;
    uint64_t lo = 0ull;

    constexpr bool IsValid() const noexcept { return hi != 0ull || lo != 0ull; }
    constexpr explicit operator bool() const noexcept { return IsValid(); }
    constexpr bool operator==(const AssetId& o) const noexcept { return hi == o.hi && lo == o.lo; }
    constexpr bool operator!=(const AssetId& o) const noexcept { return !(*this == o); }

    static AssetId FromPath(std::string_view canonicalPath) noexcept {
        if (canonicalPath.empty()) return {};
        // Dual-seed FNV-1a 64-bit mixed with SplitMix64 avalanche for collision-free 128-bit IDs
        uint64_t h1 = 14695981039346656037ull;
        uint64_t h2 = 0x9E3779B97F4A7C15ull;
        for (unsigned char c : canonicalPath) {
            h1 ^= static_cast<uint64_t>(c);
            h1 *= 1099511628211ull;
            h2 ^= static_cast<uint64_t>(c) + 0x9E3779B97F4A7C15ull + (h2 << 6u) + (h2 >> 2u);
            h2 *= 0xBF58476D1CE4E5B9ull;
        }
        auto mix64 = [](uint64_t x) noexcept {
            x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
            x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
            return x ^ (x >> 31u);
        };
        AssetId id{mix64(h1), mix64(h2)};
        if (!id.IsValid()) id.lo = 1ull;
        return id;
    }

    std::string ToHexString() const {
        char buf[33];
        std::snprintf(buf, sizeof(buf), "%016llx%016llx", static_cast<unsigned long long>(hi),
                      static_cast<unsigned long long>(lo));
        return std::string(buf);
    }
};

struct AssetIdHash {
    size_t operator()(const AssetId& id) const noexcept {
        return std::hash<uint64_t>{}(id.hi ^ (id.lo * 0x9E3779B97F4A7C15ull));
    }
};

enum class AssetState : uint8_t {
    Unloaded = 0,
    Loading = 1,
    Ready = 2,
    Failed = 3,
};

enum class AssetKind : uint8_t {
    Mesh = 0,
    Texture = 1,
    EnvironmentHdr = 2,
};

template <typename T>
struct AssetHandle {
    AssetId id{};

    constexpr bool IsValid() const noexcept { return id.IsValid(); }
    constexpr explicit operator bool() const noexcept { return IsValid(); }
    constexpr bool operator==(const AssetHandle& o) const noexcept { return id == o.id; }
    constexpr bool operator!=(const AssetHandle& o) const noexcept { return id != o.id; }
};

struct MeshAsset {
    AssetId id{};
    std::string vfsPath;
    uint32_t gpuMeshId = 0xFFFFFFFFu;
    uint32_t placeholderMeshId = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
    uint32_t primitiveCount = 0u;
    float representativeColor[3] = {0.90f, 0.90f, 0.92f};
    uint64_t gpuBytes = 0ull;
    uint32_t reloadGeneration = 0u;
};

struct TextureAsset {
    AssetId id{};
    std::string vfsPath;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t mipCount = 1u;
    bool srgb = true;
    bool isCompressed = false;
    rhi::Format format = rhi::Format::RGBA8Unorm;
    std::vector<uint8_t> rgba8;
    renderer::assets::LoadedKtx2Texture ktx2;
    uint64_t cpuBytes = 0ull;
    uint32_t reloadGeneration = 0u;
};

struct EnvironmentAsset {
    AssetId id{};
    std::string vfsPath;
    renderer::assets::LoadedHdrImage hdr;
    uint64_t cpuBytes = 0ull;
    uint32_t reloadGeneration = 0u;
};

struct AssetManagerStats {
    uint32_t totalRegistered = 0u;
    uint32_t loadingCount = 0u;
    uint32_t readyCount = 0u;
    uint32_t failedCount = 0u;
    uint32_t pendingUploadQueue = 0u;
    uint64_t totalGpuMeshBytes = 0ull;
    uint64_t totalCpuAssetBytes = 0ull;
    uint64_t uploadsCompleted = 0ull;
    uint64_t hotReloadCount = 0ull;
    uint64_t gcCollectedCount = 0ull;
    double lastPumpMs = 0.0;
};

}  // namespace engine::assets
