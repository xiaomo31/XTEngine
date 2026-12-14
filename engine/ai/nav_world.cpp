#include "engine/ai/nav_world.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <queue>

namespace engine::ai {
namespace {

// 8-direction neighbor offsets: 0..3 cardinal (E, W, N, S), 4..7 diagonal (NE, NW, SE, SW)
constexpr int32_t kDirDx[8] = {1, -1, 0, 0, 1, -1, 1, -1};
constexpr int32_t kDirDz[8] = {0, 0, 1, -1, 1, 1, -1, -1};
constexpr float kDirCost[8] = {1.0f, 1.0f, 1.0f, 1.0f, 1.41421356f, 1.41421356f, 1.41421356f,
                               1.41421356f};
// Required cardinal neighbor indices for diagonal moves to prevent corner-cutting into water/walls
constexpr int32_t kDiagCardA[4] = {0, 1, 0, 1};  // E/W
constexpr int32_t kDiagCardB[4] = {2, 2, 3, 3};  // N/S

float OctileHeuristic(int32_t ax, int32_t az, int32_t bx, int32_t bz) noexcept {
    const float dx = static_cast<float>(std::abs(ax - bx));
    const float dz = static_cast<float>(std::abs(az - bz));
    const float mn = std::min(dx, dz);
    const float mx = std::max(dx, dz);
    return (mx - mn) + 1.41421356f * mn;
}

}  // namespace

void NavWorld::Clear() {
    cells_.clear();
    stats_ = {};
}

Vec3 NavWorld::CellToWorld(int32_t ix, int32_t iz) const noexcept {
    const float wx = cfg_.minX + (static_cast<float>(ix) + 0.5f) * cfg_.cellSize;
    const float wz = cfg_.minZ + (static_cast<float>(iz) + 0.5f) * cfg_.cellSize;
    float y = 0.0f;
    if (ix >= 0 && iz >= 0 && static_cast<uint32_t>(ix) < stats_.gridW &&
        static_cast<uint32_t>(iz) < stats_.gridH) {
        y = cells_[static_cast<size_t>(iz) * stats_.gridW + static_cast<size_t>(ix)].heightY;
    }
    return {wx, y, wz};
}

bool NavWorld::WorldToCell(float wx, float wz, int32_t& outIx, int32_t& outIz) const noexcept {
    if (stats_.gridW == 0u || stats_.gridH == 0u || cfg_.cellSize <= 1e-4f) return false;
    const int32_t ix = static_cast<int32_t>(std::floor((wx - cfg_.minX) / cfg_.cellSize));
    const int32_t iz = static_cast<int32_t>(std::floor((wz - cfg_.minZ) / cfg_.cellSize));
    if (ix < 0 || iz < 0 || static_cast<uint32_t>(ix) >= stats_.gridW ||
        static_cast<uint32_t>(iz) >= stats_.gridH) {
        return false;
    }
    outIx = ix;
    outIz = iz;
    return true;
}

bool NavWorld::IsCellWalkable(int32_t ix, int32_t iz) const noexcept {
    if (ix < 0 || iz < 0 || static_cast<uint32_t>(ix) >= stats_.gridW ||
        static_cast<uint32_t>(iz) >= stats_.gridH) {
        return false;
    }
    return cells_[static_cast<size_t>(iz) * stats_.gridW + static_cast<size_t>(ix)].walkable != 0u;
}

void NavWorld::BakeFromPhysics(const physics::PhysicsWorld& physics, const NavBuildConfig& cfg) {
    const auto t0 = std::chrono::steady_clock::now();
    Clear();
    cfg_ = cfg;
    cfg_.cellSize = std::clamp(cfg.cellSize, 0.25f, 4.0f);
    cfg_.maxSlopeAngleDeg = std::clamp(cfg.maxSlopeAngleDeg, 5.0f, 75.0f);

    const float spanX = std::max(cfg_.maxX - cfg_.minX, cfg_.cellSize);
    const float spanZ = std::max(cfg_.maxZ - cfg_.minZ, cfg_.cellSize);
    stats_.gridW = std::clamp(static_cast<uint32_t>(std::ceil(spanX / cfg_.cellSize)), 2u, 256u);
    stats_.gridH = std::clamp(static_cast<uint32_t>(std::ceil(spanZ / cfg_.cellSize)), 2u, 256u);
    cells_.assign(static_cast<size_t>(stats_.gridW) * stats_.gridH, NavCell{});

    const float minWalkableNormalY = std::cos(cfg_.maxSlopeAngleDeg * 0.0174532925f);
    const float minSafeY = cfg_.waterLevel + cfg_.minWaterClearance;
    const float probeDist = std::max(cfg_.probeTopY - cfg_.probeBottomY, 1.0f);

    // 1. Sample static surfaces & HeightField columns via PhysicsWorld::Raycast
    for (uint32_t iz = 0u; iz < stats_.gridH; ++iz) {
        const float wz = cfg_.minZ + (static_cast<float>(iz) + 0.5f) * cfg_.cellSize;
        for (uint32_t ix = 0u; ix < stats_.gridW; ++ix) {
            const float wx = cfg_.minX + (static_cast<float>(ix) + 0.5f) * cfg_.cellSize;
            const physics::RayHit hit =
                physics.Raycast({wx, cfg_.probeTopY, wz}, {0.0f, -1.0f, 0.0f}, probeDist);
            if (!hit.hit) continue;
            if (hit.isStaticObstacle) continue;
            if (hit.point.y < minSafeY) continue;
            if (hit.normal.y < minWalkableNormalY) continue;

            // E14 (ENG-C-16): Reject cells overlapping static tree trunks or basalt rocks
            if (physics.HasStaticObstacleOverlap(
                    {wx, hit.point.y + cfg_.agentRadius + 0.15f, wz}, cfg_.agentRadius)) {
                continue;
            }

            // Headroom check: ensure no solid obstacle ceiling/pillar immediately overhead
            const physics::RayHit ceilHit =
                physics.Raycast({wx, hit.point.y + 0.12f, wz}, {0.0f, 1.0f, 0.0f},
                                std::max(0.25f, cfg_.agentHeight - 0.15f));
            if (ceilHit.hit) continue;

            NavCell& c = cells_[static_cast<size_t>(iz) * stats_.gridW + ix];
            c.walkable = 1u;
            c.heightY = hit.point.y;
            c.normal = hit.normal;
        }
    }

    // 2. Build deterministic 8-connected neighbor links respecting stepHeight & slope clearance
    uint32_t walkableCount = 0u;
    uint32_t edgeCount = 0u;
    const float maxStepCard = std::max(cfg_.maxStepHeight, cfg_.cellSize * std::tan(cfg_.maxSlopeAngleDeg * 0.0174532925f) + 0.12f);
    const float maxStepDiag = maxStepCard * 1.35f;

    for (uint32_t iz = 0u; iz < stats_.gridH; ++iz) {
        for (uint32_t ix = 0u; ix < stats_.gridW; ++ix) {
            NavCell& c = cells_[static_cast<size_t>(iz) * stats_.gridW + ix];
            if (!c.walkable) continue;
            ++walkableCount;

            uint8_t mask = 0u;
            // Cardinal neighbors first
            for (int d = 0; d < 4; ++d) {
                const int32_t nx = static_cast<int32_t>(ix) + kDirDx[d];
                const int32_t nz = static_cast<int32_t>(iz) + kDirDz[d];
                if (!IsCellWalkable(nx, nz)) continue;
                const NavCell& nc = cells_[static_cast<size_t>(nz) * stats_.gridW + static_cast<size_t>(nx)];
                if (std::fabs(nc.heightY - c.heightY) <= maxStepCard) {
                    mask |= static_cast<uint8_t>(1u << d);
                    ++edgeCount;
                }
            }
            // Diagonal neighbors only allowed if both adjacent cardinal links exist (zero corner-cutting)
            for (int d = 4; d < 8; ++d) {
                const int32_t cA = kDiagCardA[d - 4];
                const int32_t cB = kDiagCardB[d - 4];
                if (((mask & (1u << cA)) == 0u) || ((mask & (1u << cB)) == 0u)) continue;
                const int32_t nx = static_cast<int32_t>(ix) + kDirDx[d];
                const int32_t nz = static_cast<int32_t>(iz) + kDirDz[d];
                if (!IsCellWalkable(nx, nz)) continue;
                const NavCell& nc = cells_[static_cast<size_t>(nz) * stats_.gridW + static_cast<size_t>(nx)];
                if (std::fabs(nc.heightY - c.heightY) <= maxStepDiag) {
                    mask |= static_cast<uint8_t>(1u << d);
                    ++edgeCount;
                }
            }
            c.neighborMask = mask;
        }
    }

    stats_.walkableCells = walkableCount;
    stats_.connectedEdges = edgeCount;
    const auto t1 = std::chrono::steady_clock::now();
    stats_.lastBakeMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
}

bool NavWorld::FindNearestWalkableCell(const Vec3& worldPos, float searchRadius, int32_t& outIx,
                                       int32_t& outIz) const noexcept {
    if (!IsBaked()) return false;
    const int32_t cx = static_cast<int32_t>(std::floor((worldPos.x - cfg_.minX) / cfg_.cellSize));
    const int32_t cz = static_cast<int32_t>(std::floor((worldPos.z - cfg_.minZ) / cfg_.cellSize));
    const int32_t rCells = std::max(1, static_cast<int32_t>(std::ceil(searchRadius / cfg_.cellSize)));
    const float maxR2 = searchRadius * searchRadius;

    float bestD2 = std::numeric_limits<float>::infinity();
    int32_t bestX = -1;
    int32_t bestZ = -1;

    const int32_t z0 = std::max<int32_t>(0, cz - rCells);
    const int32_t z1 = std::min<int32_t>(static_cast<int32_t>(stats_.gridH) - 1, cz + rCells);
    const int32_t x0 = std::max<int32_t>(0, cx - rCells);
    const int32_t x1 = std::min<int32_t>(static_cast<int32_t>(stats_.gridW) - 1, cx + rCells);

    for (int32_t iz = z0; iz <= z1; ++iz) {
        for (int32_t ix = x0; ix <= x1; ++ix) {
            if (!IsCellWalkable(ix, iz)) continue;
            const Vec3 p = CellToWorld(ix, iz);
            const float dx = p.x - worldPos.x;
            const float dz = p.z - worldPos.z;
            const float d2 = dx * dx + dz * dz;
            if (d2 <= maxR2 && d2 < bestD2) {
                bestD2 = d2;
                bestX = ix;
                bestZ = iz;
            }
        }
    }
    if (bestX < 0) return false;
    outIx = bestX;
    outIz = bestZ;
    return true;
}

bool NavWorld::SampleWalkablePoint(const Vec3& worldPos, float searchRadius, Vec3& outPoint,
                                   Vec3* outNormal) const {
    int32_t ix = 0;
    int32_t iz = 0;
    if (!FindNearestWalkableCell(worldPos, searchRadius, ix, iz)) return false;
    outPoint = CellToWorld(ix, iz);
    if (outNormal) {
        *outNormal = cells_[static_cast<size_t>(iz) * stats_.gridW + static_cast<size_t>(ix)].normal;
    }
    return true;
}

bool NavWorld::HasWalkableLineOfSight(int32_t ax, int32_t az, int32_t bx,
                                      int32_t bz) const noexcept {
    if (!IsCellWalkable(ax, az) || !IsCellWalkable(bx, bz)) return false;
    const int32_t dx = bx - ax;
    const int32_t dz = bz - az;
    const int32_t steps = std::max(std::abs(dx), std::abs(dz)) * 2;
    if (steps <= 1) return true;

    const float maxStepY = std::max(
        cfg_.maxStepHeight,
        cfg_.cellSize * std::tan(cfg_.maxSlopeAngleDeg * 0.0174532925f) + 0.14f);

    int32_t prevX = ax;
    int32_t prevZ = az;
    float prevY = cells_[static_cast<size_t>(az) * stats_.gridW + static_cast<size_t>(ax)].heightY;
    for (int32_t s = 1; s <= steps; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(steps);
        const int32_t cx = static_cast<int32_t>(std::lround(static_cast<float>(ax) + static_cast<float>(dx) * t));
        const int32_t cz = static_cast<int32_t>(std::lround(static_cast<float>(az) + static_cast<float>(dz) * t));
        if (cx == prevX && cz == prevZ) continue;
        if (!IsCellWalkable(cx, cz)) return false;
        // Prevent diagonal squeeze between two unwalkable cells
        if (cx != prevX && cz != prevZ) {
            if (!IsCellWalkable(cx, prevZ) || !IsCellWalkable(prevX, cz)) return false;
        }
        const float cy = cells_[static_cast<size_t>(cz) * stats_.gridW + static_cast<size_t>(cx)].heightY;
        if (std::fabs(cy - prevY) > maxStepY * 1.4f) return false;
        prevX = cx;
        prevZ = cz;
        prevY = cy;
    }
    return true;
}

bool NavWorld::FindPath(const Vec3& start, const Vec3& goal,
                        std::vector<Vec3>& outWaypoints) const {
    outWaypoints.clear();
    if (!IsBaked()) return false;

    const float snapRadius = std::max(cfg_.cellSize * 2.2f, 1.25f);
    int32_t sx = 0, sz = 0, gx = 0, gz = 0;
    if (!FindNearestWalkableCell(start, snapRadius, sx, sz)) return false;
    if (!FindNearestWalkableCell(goal, snapRadius, gx, gz)) return false;

    const uint32_t totalCells = stats_.gridW * stats_.gridH;
    const uint32_t startIdx = static_cast<uint32_t>(sz) * stats_.gridW + static_cast<uint32_t>(sx);
    const uint32_t goalIdx = static_cast<uint32_t>(gz) * stats_.gridW + static_cast<uint32_t>(gx);

    if (startIdx == goalIdx) {
        outWaypoints.push_back(CellToWorld(gx, gz));
        return true;
    }

    struct OpenNode {
        float f = 0.0f;
        float h = 0.0f;
        uint32_t idx = 0u;
        // Strict deterministic tie-breaking (ENG-C-13)
        bool operator>(const OpenNode& o) const noexcept {
            if (std::fabs(f - o.f) > 1e-6f) return f > o.f;
            if (std::fabs(h - o.h) > 1e-6f) return h > o.h;
            return idx > o.idx;
        }
    };

    std::vector<float> gScore(totalCells, std::numeric_limits<float>::infinity());
    std::vector<uint32_t> parent(totalCells, 0xFFFFFFFFu);
    std::vector<uint8_t> closed(totalCells, 0u);

    std::priority_queue<OpenNode, std::vector<OpenNode>, std::greater<OpenNode>> open;
    const float h0 = OctileHeuristic(sx, sz, gx, gz);
    gScore[startIdx] = 0.0f;
    open.push({h0, h0, startIdx});

    bool found = false;
    while (!open.empty()) {
        const OpenNode cur = open.top();
        open.pop();
        if (closed[cur.idx]) continue;
        closed[cur.idx] = 1u;
        if (cur.idx == goalIdx) {
            found = true;
            break;
        }

        const int32_t cx = static_cast<int32_t>(cur.idx % stats_.gridW);
        const int32_t cz = static_cast<int32_t>(cur.idx / stats_.gridW);
        const NavCell& cell = cells_[cur.idx];
        const uint8_t mask = cell.neighborMask;

        for (int d = 0; d < 8; ++d) {
            if ((mask & (1u << d)) == 0u) continue;
            const int32_t nx = cx + kDirDx[d];
            const int32_t nz = cz + kDirDz[d];
            const uint32_t nIdx =
                static_cast<uint32_t>(nz) * stats_.gridW + static_cast<uint32_t>(nx);
            if (closed[nIdx]) continue;

            // Gentle slope preference penalty so agents prefer smooth trails over steep edges
            const float dh = std::fabs(cells_[nIdx].heightY - cell.heightY);
            const float stepCost = kDirCost[d] + 0.35f * dh;
            const float candG = gScore[cur.idx] + stepCost;
            if (candG + 1e-6f < gScore[nIdx]) {
                gScore[nIdx] = candG;
                parent[nIdx] = cur.idx;
                const float h = OctileHeuristic(nx, nz, gx, gz);
                open.push({candG + h, h, nIdx});
            }
        }
    }

    if (!found) return false;

    // Reconstruct raw grid cell path
    std::vector<std::pair<int32_t, int32_t>> gridPath;
    uint32_t trace = goalIdx;
    while (trace != 0xFFFFFFFFu) {
        gridPath.emplace_back(static_cast<int32_t>(trace % stats_.gridW),
                              static_cast<int32_t>(trace / stats_.gridW));
        if (trace == startIdx) break;
        trace = parent[trace];
    }
    std::reverse(gridPath.begin(), gridPath.end());

    // Funnel / Line-of-Sight string-pulling to remove grid zigzags while preserving walkable safety
    std::vector<std::pair<int32_t, int32_t>> smoothed;
    smoothed.reserve(gridPath.size());
    size_t anchor = 0u;
    smoothed.push_back(gridPath[0]);
    while (anchor + 1u < gridPath.size()) {
        size_t farthest = anchor + 1u;
        for (size_t probe = gridPath.size() - 1u; probe > anchor + 1u; --probe) {
            if (HasWalkableLineOfSight(gridPath[anchor].first, gridPath[anchor].second,
                                       gridPath[probe].first, gridPath[probe].second)) {
                farthest = probe;
                break;
            }
        }
        smoothed.push_back(gridPath[farthest]);
        anchor = farthest;
    }

    outWaypoints.reserve(smoothed.size());
    for (const auto& [ix, iz] : smoothed) {
        outWaypoints.push_back(CellToWorld(ix, iz));
    }
    return !outWaypoints.empty();
}

Vec3 NavWorld::ComputeRvoVelocity(uint32_t selfIdx, const std::vector<RvoAgentState>& agents,
                                  float timeHorizonSec) noexcept {
    if (selfIdx >= agents.size()) return {};
    const auto& self = agents[selfIdx];
    Vec3 steer{self.preferredVelocity.x, 0.0f, self.preferredVelocity.z};
    const float horizon = std::max(timeHorizonSec, 0.25f);

    Vec3 avoidSum{};
    for (uint32_t i = 0u; i < agents.size(); ++i) {
        if (i == selfIdx) continue;
        const auto& other = agents[i];
        Vec3 relPos{other.position.x - self.position.x, 0.0f, other.position.z - self.position.z};
        const float distSq = relPos.x * relPos.x + relPos.z * relPos.z;
        const float combinedR = self.radius + other.radius + 0.22f;
        const float interactR = combinedR + self.maxSpeed * horizon;
        if (distSq > interactR * interactR) continue;

        const float dist = std::sqrt(std::max(distSq, 1e-6f));
        const Vec3 dirToOther = relPos / dist;
        // Deterministic right-hand sidestep normal for head-on reciprocal deadlock breaking
        const Vec3 rightPerp{-dirToOther.z, 0.0f, dirToOther.x};

        // 1. Immediate personal-space separation repulsion
        if (dist < combinedR * 1.45f) {
            const float overlap = (combinedR * 1.45f - dist) / (combinedR * 1.45f);
            avoidSum += (-dirToOther * 1.4f + rightPerp * 0.95f) * (overlap * self.maxSpeed * 1.8f);
        }

        // 2. Reciprocal Velocity Obstacle (RVO) predictive time-to-collision sidestep
        const Vec3 relVel{self.velocity.x - other.velocity.x, 0.0f,
                          self.velocity.z - other.velocity.z};
        const float approach = relVel.x * dirToOther.x + relVel.z * dirToOther.z;
        if (approach > 0.05f) {
            const float ttc = std::max(0.05f, (dist - combinedR) / approach);
            if (ttc < horizon) {
                const float urgency = (1.0f - ttc / horizon);
                const float lateral = relVel.x * rightPerp.x + relVel.z * rightPerp.z;
                const float sideSign = (lateral >= -0.02f) ? 1.0f : -1.0f;
                avoidSum += (rightPerp * sideSign * 1.35f - dirToOther * 0.55f) *
                            (urgency * self.maxSpeed * 1.55f);
            }
        }
    }

    steer += avoidSum;
    steer.y = 0.0f;
    const float spd = std::sqrt(steer.x * steer.x + steer.z * steer.z);
    if (spd > self.maxSpeed && spd > 1e-5f) {
        steer *= (self.maxSpeed / spd);
    }
    return steer;
}

}  // namespace engine::ai
