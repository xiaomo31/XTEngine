#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <queue>
#include <span>
#include <vector>

#include "rhi/core/descs.h"

namespace rhi {

// Exact DAG execution-order reachability helper shared by TransientResourcePool backends
// (Null & Vulkan) to enforce safe multi-queue transient memory aliasing.
//
// Semantics:
// - Legacy linear mode (`!HasSyncGraph()`): passes form a single-queue total order 1 -> 2 -> ... -> N;
//   resource A happens-before resource B iff A.lastUse < B.firstUse.
// - DAG sync-graph mode (`HasSyncGraph()`): passes form a partial order defined by directed
//   synchronization edges `srcPass -> dstPass` (same-queue sequential edges + cross-queue semaphore edges).
//   Resource A strictly happens-before resource B iff EVERY pass using A reaches EVERY pass using B
//   in the strict transitive closure of the sync graph (`u ->+ v`).
//   Two resources may safely alias the same physical memory chunk iff HappensBefore(A, B) || HappensBefore(B, A).
class TransientPassReachability {
public:
    struct ResourceUseSet {
        uint32_t firstUse = 0;  // 1-indexed
        uint32_t lastUse = 0;   // 1-indexed
        std::vector<uint32_t> passes;  // 0-indexed, sorted & deduplicated
        std::vector<uint64_t> mask;    // bitset of size `words_`
    };

    void Reset() {
        passCount_ = 0;
        words_ = 0;
        hasSyncGraph_ = false;
        reach_.clear();
    }

    Result ConfigureLinear(uint32_t passCount) {
        if (passCount == 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "TransientPassReachability passCount must be >= 1");
        }
        passCount_ = passCount;
        words_ = (static_cast<size_t>(passCount) + 63u) / 64u;
        hasSyncGraph_ = false;
        reach_.clear();
        return Result::Success();
    }

    Result ConfigureSyncGraph(uint32_t passCount, std::span<const TransientPassSyncEdge> edges) {
        if (passCount == 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "DeclarePassSyncGraph requires passCount >= 1");
        }

        std::vector<std::vector<uint32_t>> adj(passCount);
        std::vector<uint32_t> indegree(passCount, 0);

        for (const auto& e : edges) {
            if (e.srcPass < 1 || e.srcPass > passCount || e.dstPass < 1 || e.dstPass > passCount) {
                return Result::Failure(ErrorCode::InvalidArgument,
                                       "TransientPassSyncEdge pass index out of declaredPasses range");
            }
            if (e.srcPass == e.dstPass) {
                return Result::Failure(ErrorCode::ValidationFailed,
                                       "Self-loop detected in TransientPassSyncGraph");
            }
            const uint32_t u = e.srcPass - 1u;
            const uint32_t v = e.dstPass - 1u;
            auto& out = adj[u];
            if (std::find(out.begin(), out.end(), v) == out.end()) {
                out.push_back(v);
                ++indegree[v];
            }
        }

        // Kahn topological sort to validate acyclicity and compute reverse-topo closure order
        std::queue<uint32_t> q;
        for (uint32_t u = 0; u < passCount; ++u) {
            if (indegree[u] == 0) q.push(u);
        }
        std::vector<uint32_t> topo;
        topo.reserve(passCount);
        while (!q.empty()) {
            const uint32_t u = q.front();
            q.pop();
            topo.push_back(u);
            for (uint32_t v : adj[u]) {
                if (--indegree[v] == 0) {
                    q.push(v);
                }
            }
        }
        if (topo.size() != passCount) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Cycle detected in TransientPassSyncGraph");
        }

        const size_t words = (static_cast<size_t>(passCount) + 63u) / 64u;
        std::vector<uint64_t> reach(static_cast<size_t>(passCount) * words, 0ull);
        for (size_t ti = topo.size(); ti > 0u; --ti) {
            const uint32_t u = topo[ti - 1u];
            uint64_t* rowU = &reach[static_cast<size_t>(u) * words];
            for (uint32_t v : adj[u]) {
                rowU[v >> 6u] |= (1ull << (v & 63u));
                const uint64_t* rowV = &reach[static_cast<size_t>(v) * words];
                for (size_t w = 0; w < words; ++w) {
                    rowU[w] |= rowV[w];
                }
            }
        }

        passCount_ = passCount;
        words_ = words;
        hasSyncGraph_ = true;
        reach_ = std::move(reach);
        return Result::Success();
    }

    Result BuildUseSet(uint32_t firstUse, uint32_t lastUse,
                       std::span<const uint32_t> explicitPasses, ResourceUseSet& out) const {
        out = {};
        if (passCount_ == 0) {
            return Result::Failure(ErrorCode::InvalidState, "Declared pass count is 0");
        }
        if (firstUse < 1 || lastUse < firstUse || lastUse > passCount_) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Transient resource [firstUse, lastUse] out of declaredPasses range");
        }

        out.firstUse = firstUse;
        out.lastUse = lastUse;
        if (!hasSyncGraph_) {
            // Still validate explicitPasses if provided by caller
            for (uint32_t p : explicitPasses) {
                if (p < 1 || p > passCount_) {
                    return Result::Failure(
                        ErrorCode::InvalidArgument,
                        "Transient resource usePasses entry out of declaredPasses range");
                }
            }
            return Result::Success();
        }

        out.mask.assign(words_, 0ull);
        if (!explicitPasses.empty()) {
            out.passes.reserve(explicitPasses.size());
            for (uint32_t p : explicitPasses) {
                if (p < 1 || p > passCount_) {
                    return Result::Failure(
                        ErrorCode::InvalidArgument,
                        "Transient resource usePasses entry out of declaredPasses range");
                }
                const uint32_t idx = p - 1u;
                const uint64_t bit = 1ull << (idx & 63u);
                if ((out.mask[idx >> 6u] & bit) == 0ull) {
                    out.mask[idx >> 6u] |= bit;
                    out.passes.push_back(idx);
                }
            }
            std::sort(out.passes.begin(), out.passes.end());
            out.firstUse = out.passes.front() + 1u;
            out.lastUse = out.passes.back() + 1u;
        } else {
            out.passes.reserve(static_cast<size_t>(lastUse - firstUse + 1u));
            for (uint32_t p = firstUse; p <= lastUse; ++p) {
                const uint32_t idx = p - 1u;
                out.mask[idx >> 6u] |= (1ull << (idx & 63u));
                out.passes.push_back(idx);
            }
        }
        return Result::Success();
    }

    bool HappensBefore(const ResourceUseSet& a, const ResourceUseSet& b) const noexcept {
        if (!hasSyncGraph_) {
            return a.lastUse < b.firstUse;
        }
        if (a.passes.empty() || b.passes.empty() || words_ == 0) {
            return false;
        }
        for (uint32_t u : a.passes) {
            const uint64_t* rowU = &reach_[static_cast<size_t>(u) * words_];
            for (size_t w = 0; w < words_; ++w) {
                if ((rowU[w] & b.mask[w]) != b.mask[w]) {
                    return false;
                }
            }
        }
        return true;
    }

    bool CanAlias(const ResourceUseSet& a, const ResourceUseSet& b) const noexcept {
        return HappensBefore(a, b) || HappensBefore(b, a);
    }

    bool Reaches(uint32_t srcPass1Based, uint32_t dstPass1Based) const noexcept {
        if (srcPass1Based < 1 || srcPass1Based > passCount_ || dstPass1Based < 1 ||
            dstPass1Based > passCount_) {
            return false;
        }
        if (!hasSyncGraph_) {
            return srcPass1Based < dstPass1Based;
        }
        const uint32_t u = srcPass1Based - 1u;
        const uint32_t v = dstPass1Based - 1u;
        return (reach_[static_cast<size_t>(u) * words_ + (v >> 6u)] & (1ull << (v & 63u))) != 0ull;
    }

    bool HasSyncGraph() const noexcept { return hasSyncGraph_; }
    uint32_t GetPassCount() const noexcept { return passCount_; }

private:
    uint32_t passCount_ = 0;
    size_t words_ = 0;
    bool hasSyncGraph_ = false;
    std::vector<uint64_t> reach_;
};

}  // namespace rhi
