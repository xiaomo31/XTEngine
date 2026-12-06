#pragma once

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "engine/core/math.h"

namespace engine::physics {

// E4: Dynamic AABB Tree (BVH) with SAH insertion, fat AABBs, and AVL-style rotations.
// Provides O(log N) broad-phase overlap queries, deterministic pair extraction, and fast raycasts.
class DynamicBvh {
public:
    static constexpr int32_t kNullNode = -1;
    static constexpr float kDefaultFatMargin = 0.08f;

    DynamicBvh() = default;

    void Clear();
    int32_t InsertProxy(const Aabb& tightAabb, uint32_t userData);
    void RemoveProxy(int32_t proxyId);
    // Returns true if the fat AABB was exceeded and the proxy was re-inserted.
    bool UpdateProxy(int32_t proxyId, const Aabb& tightAabb, const Vec3& displacement = {});

    const Aabb& GetFatAabb(int32_t proxyId) const noexcept { return nodes_[proxyId].aabb; }
    uint32_t GetUserData(int32_t proxyId) const noexcept { return nodes_[proxyId].userData; }
    uint32_t GetNodeCount() const noexcept { return nodeCount_; }
    uint32_t GetLeafCount() const noexcept { return leafCount_; }
    int32_t GetRoot() const noexcept { return root_; }

    // Calls cb(proxyId, userData) for every leaf overlapping queryAabb; return false to stop early.
    void QueryAabb(const Aabb& queryAabb,
                   const std::function<bool(int32_t proxyId, uint32_t userData)>& cb) const;

    // Collects all unique overlapping leaf userData pairs sorted canonically (a < b) for determinism.
    void CollectOverlappingPairs(std::vector<std::pair<uint32_t, uint32_t>>& outPairs) const;

    // Raycast traversal sorted by near-t. leafTest(proxyId, userData, currentMaxDist) returns
    // updated maxDist (<= currentMaxDist) when a closer hit is found, or negative to abort.
    void Raycast(const Vec3& origin, const Vec3& dir, float maxDist,
                 const std::function<float(int32_t proxyId, uint32_t userData, float curMaxDist)>&
                     leafTest) const;

private:
    struct Node {
        Aabb aabb{};
        uint32_t userData = 0u;
        int32_t parentOrNext = kNullNode;
        int32_t left = kNullNode;
        int32_t right = kNullNode;
        int32_t height = -1;  // -1 = free, 0 = leaf, >0 = internal

        bool IsLeaf() const noexcept { return left == kNullNode; }
    };

    int32_t AllocateNode();
    void FreeNode(int32_t nodeId);
    void InsertLeaf(int32_t leafId);
    void RemoveLeaf(int32_t leafId);
    int32_t Balance(int32_t indexA);

    std::vector<Node> nodes_;
    int32_t root_ = kNullNode;
    int32_t freeList_ = kNullNode;
    uint32_t nodeCount_ = 0u;
    uint32_t leafCount_ = 0u;
};

}  // namespace engine::physics
