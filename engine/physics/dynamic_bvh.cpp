#include "engine/physics/dynamic_bvh.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::physics {

void DynamicBvh::Clear() {
    nodes_.clear();
    root_ = kNullNode;
    freeList_ = kNullNode;
    nodeCount_ = 0u;
    leafCount_ = 0u;
}

int32_t DynamicBvh::AllocateNode() {
    if (freeList_ == kNullNode) {
        const int32_t id = static_cast<int32_t>(nodes_.size());
        nodes_.emplace_back();
        ++nodeCount_;
        return id;
    }
    const int32_t id = freeList_;
    freeList_ = nodes_[id].parentOrNext;
    nodes_[id] = Node{};
    ++nodeCount_;
    return id;
}

void DynamicBvh::FreeNode(int32_t nodeId) {
    nodes_[nodeId].parentOrNext = freeList_;
    nodes_[nodeId].height = -1;
    nodes_[nodeId].left = kNullNode;
    nodes_[nodeId].right = kNullNode;
    freeList_ = nodeId;
    if (nodeCount_ > 0u) --nodeCount_;
}

int32_t DynamicBvh::InsertProxy(const Aabb& tightAabb, uint32_t userData) {
    const int32_t leaf = AllocateNode();
    nodes_[leaf].aabb = tightAabb.Expanded(kDefaultFatMargin);
    nodes_[leaf].userData = userData;
    nodes_[leaf].height = 0;
    nodes_[leaf].left = kNullNode;
    nodes_[leaf].right = kNullNode;
    InsertLeaf(leaf);
    ++leafCount_;
    return leaf;
}

void DynamicBvh::RemoveProxy(int32_t proxyId) {
    if (proxyId < 0 || static_cast<size_t>(proxyId) >= nodes_.size()) return;
    if (nodes_[proxyId].height < 0) return;
    RemoveLeaf(proxyId);
    FreeNode(proxyId);
    if (leafCount_ > 0u) --leafCount_;
}

bool DynamicBvh::UpdateProxy(int32_t proxyId, const Aabb& tightAabb, const Vec3& displacement) {
    if (proxyId < 0 || static_cast<size_t>(proxyId) >= nodes_.size()) return false;
    if (nodes_[proxyId].height < 0) return false;

    const Aabb fatAabb = tightAabb.Expanded(kDefaultFatMargin);
    const Aabb hugeAabb = fatAabb.Expanded(kDefaultFatMargin * 3.0f);
    if (nodes_[proxyId].aabb.Contains(tightAabb) && hugeAabb.Contains(nodes_[proxyId].aabb)) {
        return false;
    }

    RemoveLeaf(proxyId);

    Aabb expanded = fatAabb;
    const Vec3 pred = displacement * 2.0f;
    if (pred.x < 0.0f) expanded.min.x += pred.x;
    else expanded.max.x += pred.x;
    if (pred.y < 0.0f) expanded.min.y += pred.y;
    else expanded.max.y += pred.y;
    if (pred.z < 0.0f) expanded.min.z += pred.z;
    else expanded.max.z += pred.z;

    nodes_[proxyId].aabb = expanded;
    InsertLeaf(proxyId);
    return true;
}

void DynamicBvh::InsertLeaf(int32_t leaf) {
    if (root_ == kNullNode) {
        root_ = leaf;
        nodes_[root_].parentOrNext = kNullNode;
        return;
    }

    // Surface Area Heuristic (SAH) descent to choose best sibling
    const Aabb leafAabb = nodes_[leaf].aabb;
    int32_t index = root_;
    while (!nodes_[index].IsLeaf()) {
        const int32_t left = nodes_[index].left;
        const int32_t right = nodes_[index].right;
        const float area = nodes_[index].aabb.SurfaceArea();
        const Aabb combined = Aabb::Union(nodes_[index].aabb, leafAabb);
        const float combinedArea = combined.SurfaceArea();

        const float cost = 2.0f * combinedArea;
        const float inheritanceCost = 2.0f * (combinedArea - area);

        auto childCost = [&](int32_t child) -> float {
            const Aabb merged = Aabb::Union(leafAabb, nodes_[child].aabb);
            if (nodes_[child].IsLeaf()) {
                return merged.SurfaceArea() + inheritanceCost;
            }
            return (merged.SurfaceArea() - nodes_[child].aabb.SurfaceArea()) + inheritanceCost;
        };

        const float costLeft = childCost(left);
        const float costRight = childCost(right);
        if (cost < costLeft && cost < costRight) {
            break;
        }
        index = (costLeft < costRight) ? left : right;
    }

    const int32_t sibling = index;
    const int32_t oldParent = nodes_[sibling].parentOrNext;
    const int32_t newParent = AllocateNode();
    nodes_[newParent].parentOrNext = oldParent;
    nodes_[newParent].aabb = Aabb::Union(leafAabb, nodes_[sibling].aabb);
    nodes_[newParent].height = nodes_[sibling].height + 1;

    if (oldParent != kNullNode) {
        if (nodes_[oldParent].left == sibling) {
            nodes_[oldParent].left = newParent;
        } else {
            nodes_[oldParent].right = newParent;
        }
    } else {
        root_ = newParent;
    }

    nodes_[newParent].left = sibling;
    nodes_[newParent].right = leaf;
    nodes_[sibling].parentOrNext = newParent;
    nodes_[leaf].parentOrNext = newParent;

    // Walk back up refitting AABBs and rebalancing tree
    int32_t walk = nodes_[leaf].parentOrNext;
    while (walk != kNullNode) {
        walk = Balance(walk);
        const int32_t left = nodes_[walk].left;
        const int32_t right = nodes_[walk].right;
        nodes_[walk].height = 1 + std::max(nodes_[left].height, nodes_[right].height);
        nodes_[walk].aabb = Aabb::Union(nodes_[left].aabb, nodes_[right].aabb);
        walk = nodes_[walk].parentOrNext;
    }
}

void DynamicBvh::RemoveLeaf(int32_t leaf) {
    if (leaf == root_) {
        root_ = kNullNode;
        return;
    }

    const int32_t parent = nodes_[leaf].parentOrNext;
    const int32_t grandParent = nodes_[parent].parentOrNext;
    const int32_t sibling =
        (nodes_[parent].left == leaf) ? nodes_[parent].right : nodes_[parent].left;

    if (grandParent != kNullNode) {
        if (nodes_[grandParent].left == parent) {
            nodes_[grandParent].left = sibling;
        } else {
            nodes_[grandParent].right = sibling;
        }
        nodes_[sibling].parentOrNext = grandParent;
        FreeNode(parent);

        int32_t walk = grandParent;
        while (walk != kNullNode) {
            walk = Balance(walk);
            const int32_t left = nodes_[walk].left;
            const int32_t right = nodes_[walk].right;
            nodes_[walk].aabb = Aabb::Union(nodes_[left].aabb, nodes_[right].aabb);
            nodes_[walk].height = 1 + std::max(nodes_[left].height, nodes_[right].height);
            walk = nodes_[walk].parentOrNext;
        }
    } else {
        root_ = sibling;
        nodes_[sibling].parentOrNext = kNullNode;
        FreeNode(parent);
    }
}

int32_t DynamicBvh::Balance(int32_t iA) {
    Node& A = nodes_[iA];
    if (A.IsLeaf() || A.height < 2) return iA;

    const int32_t iB = A.left;
    const int32_t iC = A.right;
    Node& B = nodes_[iB];
    Node& C = nodes_[iC];
    const int32_t balance = C.height - B.height;

    // Rotate C up
    if (balance > 1) {
        const int32_t iF = C.left;
        const int32_t iG = C.right;
        Node& F = nodes_[iF];
        Node& G = nodes_[iG];

        C.left = iA;
        C.parentOrNext = A.parentOrNext;
        A.parentOrNext = iC;
        if (C.parentOrNext != kNullNode) {
            if (nodes_[C.parentOrNext].left == iA) nodes_[C.parentOrNext].left = iC;
            else nodes_[C.parentOrNext].right = iC;
        } else {
            root_ = iC;
        }

        if (F.height > G.height) {
            C.right = iF;
            A.right = iG;
            G.parentOrNext = iA;
            A.aabb = Aabb::Union(B.aabb, G.aabb);
            C.aabb = Aabb::Union(A.aabb, F.aabb);
            A.height = 1 + std::max(B.height, G.height);
            C.height = 1 + std::max(A.height, F.height);
        } else {
            C.right = iG;
            A.right = iF;
            F.parentOrNext = iA;
            A.aabb = Aabb::Union(B.aabb, F.aabb);
            C.aabb = Aabb::Union(A.aabb, G.aabb);
            A.height = 1 + std::max(B.height, F.height);
            C.height = 1 + std::max(A.height, G.height);
        }
        return iC;
    }

    // Rotate B up
    if (balance < -1) {
        const int32_t iD = B.left;
        const int32_t iE = B.right;
        Node& D = nodes_[iD];
        Node& E = nodes_[iE];

        B.left = iA;
        B.parentOrNext = A.parentOrNext;
        A.parentOrNext = iB;
        if (B.parentOrNext != kNullNode) {
            if (nodes_[B.parentOrNext].left == iA) nodes_[B.parentOrNext].left = iB;
            else nodes_[B.parentOrNext].right = iB;
        } else {
            root_ = iB;
        }

        if (D.height > E.height) {
            B.right = iD;
            A.left = iE;
            E.parentOrNext = iA;
            A.aabb = Aabb::Union(C.aabb, E.aabb);
            B.aabb = Aabb::Union(A.aabb, D.aabb);
            A.height = 1 + std::max(C.height, E.height);
            B.height = 1 + std::max(A.height, D.height);
        } else {
            B.right = iE;
            A.left = iD;
            D.parentOrNext = iA;
            A.aabb = Aabb::Union(C.aabb, D.aabb);
            B.aabb = Aabb::Union(A.aabb, E.aabb);
            A.height = 1 + std::max(C.height, D.height);
            B.height = 1 + std::max(A.height, E.height);
        }
        return iB;
    }
    return iA;
}

void DynamicBvh::QueryAabb(
    const Aabb& queryAabb,
    const std::function<bool(int32_t proxyId, uint32_t userData)>& cb) const {
    if (root_ == kNullNode) return;
    std::vector<int32_t> stack;
    stack.reserve(64u);
    stack.push_back(root_);
    while (!stack.empty()) {
        const int32_t id = stack.back();
        stack.pop_back();
        if (id == kNullNode) continue;
        const Node& n = nodes_[id];
        if (!n.aabb.Overlaps(queryAabb)) continue;
        if (n.IsLeaf()) {
            if (!cb(id, n.userData)) return;
        } else {
            stack.push_back(n.left);
            stack.push_back(n.right);
        }
    }
}

void DynamicBvh::CollectOverlappingPairs(
    std::vector<std::pair<uint32_t, uint32_t>>& outPairs) const {
    outPairs.clear();
    if (root_ == kNullNode) return;

    std::vector<int32_t> stack;
    stack.reserve(64u);

    for (size_t i = 0; i < nodes_.size(); ++i) {
        const Node& leaf = nodes_[i];
        if (leaf.height != 0 || !leaf.IsLeaf()) continue;
        const uint32_t uA = leaf.userData;

        stack.clear();
        stack.push_back(root_);
        while (!stack.empty()) {
            const int32_t id = stack.back();
            stack.pop_back();
            const Node& n = nodes_[id];
            if (!n.aabb.Overlaps(leaf.aabb)) continue;
            if (n.IsLeaf()) {
                if (n.userData > uA) {
                    outPairs.emplace_back(uA, n.userData);
                }
            } else {
                stack.push_back(n.left);
                stack.push_back(n.right);
            }
        }
    }

    std::sort(outPairs.begin(), outPairs.end());
}

void DynamicBvh::Raycast(
    const Vec3& origin, const Vec3& dir, float maxDist,
    const std::function<float(int32_t proxyId, uint32_t userData, float curMaxDist)>& leafTest)
    const {
    if (root_ == kNullNode || maxDist <= 0.0f) return;

    const Vec3 invDir{
        (std::fabs(dir.x) > 1e-8f) ? (1.0f / dir.x) : 1e30f,
        (std::fabs(dir.y) > 1e-8f) ? (1.0f / dir.y) : 1e30f,
        (std::fabs(dir.z) > 1e-8f) ? (1.0f / dir.z) : 1e30f,
    };

    float bestDist = maxDist;
    float rootT = 0.0f;
    if (!nodes_[root_].aabb.IntersectRay(origin, invDir, bestDist, rootT)) return;

    struct StackItem {
        int32_t nodeId;
        float tMin;
    };
    std::vector<StackItem> stack;
    stack.reserve(64u);
    stack.push_back({root_, rootT});

    while (!stack.empty()) {
        const StackItem cur = stack.back();
        stack.pop_back();
        if (cur.tMin > bestDist) continue;
        const Node& n = nodes_[cur.nodeId];
        if (n.IsLeaf()) {
            const float nextDist = leafTest(cur.nodeId, n.userData, bestDist);
            if (nextDist < 0.0f) return;
            if (nextDist < bestDist) bestDist = nextDist;
        } else {
            float tL = 0.0f;
            float tR = 0.0f;
            const bool hitL =
                (n.left != kNullNode) && nodes_[n.left].aabb.IntersectRay(origin, invDir, bestDist, tL);
            const bool hitR = (n.right != kNullNode) &&
                              nodes_[n.right].aabb.IntersectRay(origin, invDir, bestDist, tR);
            if (hitL && hitR) {
                // Push farther child first so closer child is popped next
                if (tL < tR) {
                    stack.push_back({n.right, tR});
                    stack.push_back({n.left, tL});
                } else {
                    stack.push_back({n.left, tL});
                    stack.push_back({n.right, tR});
                }
            } else if (hitL) {
                stack.push_back({n.left, tL});
            } else if (hitR) {
                stack.push_back({n.right, tR});
            }
        }
    }
}

}  // namespace engine::physics
