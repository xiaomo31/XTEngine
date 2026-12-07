#include "engine/renderer/assets/meshlet_builder.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace renderer::assets {
namespace {

struct Vec3f {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

Vec3f operator+(Vec3f a, Vec3f b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3f operator-(Vec3f a, Vec3f b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3f operator*(Vec3f a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }

float Dot(Vec3f a, Vec3f b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3f Cross(Vec3f a, Vec3f b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

float LengthSq(Vec3f a) noexcept { return Dot(a, a); }
float Length(Vec3f a) noexcept { return std::sqrt(LengthSq(a)); }

Vec3f NormalizeSafe(Vec3f a) noexcept {
    const float len = Length(a);
    if (len <= 1e-7f) return {0.0f, 0.0f, 0.0f};
    return a * (1.0f / len);
}

struct TriInfo {
    uint32_t i0 = 0, i1 = 0, i2 = 0;
    Vec3f centroid{};
    Vec3f normal{};
    bool validNormal = false;
};

void ComputeMeshletBounds(MeshletGpuDesc& desc, std::span<const SceneVertex> vertices,
                          const std::vector<uint32_t>& localGlobalVerts,
                          const std::vector<uint32_t>& packedTris, uint32_t triStart,
                          uint32_t triCount, uint32_t baseVertexOffset) {
    if (localGlobalVerts.empty()) return;

    Vec3f mn{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
             std::numeric_limits<float>::max()};
    Vec3f mx{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
             std::numeric_limits<float>::lowest()};

    for (uint32_t gv : localGlobalVerts) {
        const SceneVertex& v = vertices[gv - baseVertexOffset];
        mn.x = std::min(mn.x, v.px);
        mn.y = std::min(mn.y, v.py);
        mn.z = std::min(mn.z, v.pz);
        mx.x = std::max(mx.x, v.px);
        mx.y = std::max(mx.y, v.py);
        mx.z = std::max(mx.z, v.pz);
    }

    const Vec3f center = (mn + mx) * 0.5f;
    float maxR2 = 0.0f;
    for (uint32_t gv : localGlobalVerts) {
        const SceneVertex& v = vertices[gv - baseVertexOffset];
        const Vec3f d{v.px - center.x, v.py - center.y, v.pz - center.z};
        maxR2 = std::max(maxR2, LengthSq(d));
    }
    const float radius = std::sqrt(maxR2);

    desc.boundSphere[0] = center.x;
    desc.boundSphere[1] = center.y;
    desc.boundSphere[2] = center.z;
    desc.boundSphere[3] = radius;

    // 计算法线锥：平均面法线 + 保守顶点 apex + sin(halfAngle)
    Vec3f axisSum{};
    uint32_t validNormCount = 0;
    struct LocalTriNorm {
        Vec3f p0, p1, p2;
        Vec3f n;
    };
    std::vector<LocalTriNorm> triNorms;
    triNorms.reserve(triCount);

    for (uint32_t t = 0; t < triCount; ++t) {
        const uint32_t packed = packedTris[triStart + t];
        const uint32_t l0 = packed & 0xFFu;
        const uint32_t l1 = (packed >> 8u) & 0xFFu;
        const uint32_t l2 = (packed >> 16u) & 0xFFu;
        const SceneVertex& sv0 = vertices[localGlobalVerts[l0] - baseVertexOffset];
        const SceneVertex& sv1 = vertices[localGlobalVerts[l1] - baseVertexOffset];
        const SceneVertex& sv2 = vertices[localGlobalVerts[l2] - baseVertexOffset];
        const Vec3f p0{sv0.px, sv0.py, sv0.pz};
        const Vec3f p1{sv1.px, sv1.py, sv1.pz};
        const Vec3f p2{sv2.px, sv2.py, sv2.pz};
        const Vec3f n = NormalizeSafe(Cross(p1 - p0, p2 - p0));
        if (LengthSq(n) > 0.5f) {
            axisSum = axisSum + n;
            ++validNormCount;
            triNorms.push_back({p0, p1, p2, n});
        }
    }

    if (validNormCount == 0u) {
        desc.coneApexAndCutoff[3] = 1.0f;
        return;
    }

    const Vec3f axis = NormalizeSafe(axisSum);
    if (LengthSq(axis) < 0.5f) {
        desc.coneApexAndCutoff[3] = 1.0f;
        return;
    }

    float minDot = 1.0f;
    for (const auto& tn : triNorms) {
        minDot = std::min(minDot, Dot(tn.n, axis));
    }

    desc.coneAxisAndPad[0] = axis.x;
    desc.coneAxisAndPad[1] = axis.y;
    desc.coneAxisAndPad[2] = axis.z;
    desc.coneAxisAndPad[3] = 0.0f;

    // 半角 >= ~87°（例如覆盖全部 6 面的单簇立方体）时关闭法线锥背面剔除
    if (minDot <= 0.05f) {
        desc.coneApexAndCutoff[0] = center.x;
        desc.coneApexAndCutoff[1] = center.y;
        desc.coneApexAndCutoff[2] = center.z;
        desc.coneApexAndCutoff[3] = 1.0f;
        return;
    }

    // 求解保守 apex = center - axis * maxOffset，使簇内全部三角形顶点满足 dot(P - apex, n_t) >= 0
    float maxOffset = 0.0f;
    for (const auto& tn : triNorms) {
        const float denom = Dot(axis, tn.n);
        if (denom <= 1e-4f) continue;
        const Vec3f pts[3] = {tn.p0, tn.p1, tn.p2};
        for (const Vec3f& p : pts) {
            const float off = -Dot(p - center, tn.n) / denom;
            maxOffset = std::max(maxOffset, off);
        }
    }

    const Vec3f apex = center - axis * maxOffset;
    const float sinHalf = std::sqrt(std::max(0.0f, 1.0f - minDot * minDot));
    desc.coneApexAndCutoff[0] = apex.x;
    desc.coneApexAndCutoff[1] = apex.y;
    desc.coneApexAndCutoff[2] = apex.z;
    desc.coneApexAndCutoff[3] = std::min(1.0f, sinHalf + 1e-3f);
}

}  // namespace

BoundingSphere ComputeBoundingSphere(std::span<const SceneVertex> vertices) {
    BoundingSphere bs{};
    if (vertices.empty()) return bs;

    float minX = std::numeric_limits<float>::max();
    float minY = std::numeric_limits<float>::max();
    float minZ = std::numeric_limits<float>::max();
    float maxX = std::numeric_limits<float>::lowest();
    float maxY = std::numeric_limits<float>::lowest();
    float maxZ = std::numeric_limits<float>::lowest();
    for (const auto& v : vertices) {
        minX = std::min(minX, v.px);
        minY = std::min(minY, v.py);
        minZ = std::min(minZ, v.pz);
        maxX = std::max(maxX, v.px);
        maxY = std::max(maxY, v.py);
        maxZ = std::max(maxZ, v.pz);
    }

    bs.cx = 0.5f * (minX + maxX);
    bs.cy = 0.5f * (minY + maxY);
    bs.cz = 0.5f * (minZ + maxZ);

    float maxR2 = 0.0f;
    for (const auto& v : vertices) {
        const float dx = v.px - bs.cx;
        const float dy = v.py - bs.cy;
        const float dz = v.pz - bs.cz;
        maxR2 = std::max(maxR2, dx * dx + dy * dy + dz * dz);
    }
    bs.radius = std::sqrt(maxR2);
    return bs;
}

void ComputeVertexTangents(std::span<SceneVertex> vertices, std::span<const uint32_t> indices) {
    if (vertices.empty()) return;
    std::vector<Vec3f> tan1(vertices.size(), Vec3f{});
    std::vector<Vec3f> tan2(vertices.size(), Vec3f{});

    for (size_t t = 0; t + 2 < indices.size(); t += 3) {
        const uint32_t i0 = indices[t + 0];
        const uint32_t i1 = indices[t + 1];
        const uint32_t i2 = indices[t + 2];
        if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size()) continue;

        const SceneVertex& v0 = vertices[i0];
        const SceneVertex& v1 = vertices[i1];
        const SceneVertex& v2 = vertices[i2];

        const float x1 = v1.px - v0.px;
        const float y1 = v1.py - v0.py;
        const float z1 = v1.pz - v0.pz;
        const float x2 = v2.px - v0.px;
        const float y2 = v2.py - v0.py;
        const float z2 = v2.pz - v0.pz;

        const float s1 = v1.u - v0.u;
        const float t1 = v1.v - v0.v;
        const float s2 = v2.u - v0.u;
        const float t2 = v2.v - v0.v;

        const float det = s1 * t2 - s2 * t1;
        if (std::abs(det) < 1e-8f) continue;
        const float invDet = 1.0f / det;

        const Vec3f sdir{(t2 * x1 - t1 * x2) * invDet, (t2 * y1 - t1 * y2) * invDet,
                         (t2 * z1 - t1 * z2) * invDet};
        const Vec3f tdir{(s1 * x2 - s2 * x1) * invDet, (s1 * y2 - s2 * y1) * invDet,
                         (s1 * z2 - s2 * z1) * invDet};

        for (uint32_t idx : {i0, i1, i2}) {
            tan1[idx] = tan1[idx] + sdir;
            tan2[idx] = tan2[idx] + tdir;
        }
    }

    for (size_t i = 0; i < vertices.size(); ++i) {
        SceneVertex& v = vertices[i];
        const Vec3f n = NormalizeSafe({v.nx, v.ny, v.nz});
        Vec3f t = tan1[i];
        // Gram-Schmidt 正交化
        t = NormalizeSafe(t - n * Dot(n, t));
        if (LengthSq(t) < 1e-6f) {
            const Vec3f up = (std::abs(n.y) < 0.95f) ? Vec3f{0.0f, 1.0f, 0.0f}
                                                     : Vec3f{1.0f, 0.0f, 0.0f};
            t = NormalizeSafe(Cross(up, n));
        }
        const float handedness = (Dot(Cross(n, t), tan2[i]) < 0.0f) ? -1.0f : 1.0f;
        v.tx = t.x;
        v.ty = t.y;
        v.tz = t.z;
        v.tw = handedness;
    }
}

MeshletBuildOutput BuildMeshlets(std::span<const SceneVertex> vertices,
                                 std::span<const uint32_t> indices, uint32_t baseVertexOffset,
                                 uint32_t maxVertices, uint32_t maxTriangles) {
    MeshletBuildOutput out{};
    uint32_t first = 0, count = 0;
    AppendMeshlets(out, vertices, indices, baseVertexOffset, first, count, maxVertices,
                   maxTriangles);
    return out;
}

void AppendMeshlets(MeshletBuildOutput& dst, std::span<const SceneVertex> vertices,
                    std::span<const uint32_t> indices, uint32_t baseVertexOffset,
                    uint32_t& outFirstMeshlet, uint32_t& outMeshletCount, uint32_t maxVertices,
                    uint32_t maxTriangles) {
    outFirstMeshlet = static_cast<uint32_t>(dst.meshlets.size());
    outMeshletCount = 0;

    if (vertices.empty() || indices.size() < 3) return;
    maxVertices = std::clamp<uint32_t>(maxVertices, 3u, 255u);
    maxTriangles = std::max<uint32_t>(1u, maxTriangles);

    const uint32_t vertCount = static_cast<uint32_t>(vertices.size());
    const uint32_t rawTriCount = static_cast<uint32_t>(indices.size() / 3u);

    std::vector<TriInfo> tris;
    tris.reserve(rawTriCount);
    std::vector<std::vector<uint32_t>> vertToTris(vertCount);

    for (uint32_t t = 0; t < rawTriCount; ++t) {
        const uint32_t i0 = indices[t * 3u + 0u];
        const uint32_t i1 = indices[t * 3u + 1u];
        const uint32_t i2 = indices[t * 3u + 2u];
        if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) continue;
        if (i0 == i1 || i1 == i2 || i2 == i0) continue;

        const Vec3f p0{vertices[i0].px, vertices[i0].py, vertices[i0].pz};
        const Vec3f p1{vertices[i1].px, vertices[i1].py, vertices[i1].pz};
        const Vec3f p2{vertices[i2].px, vertices[i2].py, vertices[i2].pz};
        const Vec3f n = NormalizeSafe(Cross(p1 - p0, p2 - p0));

        const uint32_t tid = static_cast<uint32_t>(tris.size());
        tris.push_back({i0, i1, i2, (p0 + p1 + p2) * (1.0f / 3.0f), n, LengthSq(n) > 0.5f});
        vertToTris[i0].push_back(tid);
        vertToTris[i1].push_back(tid);
        vertToTris[i2].push_back(tid);
    }

    if (tris.empty()) return;

    const uint32_t triCount = static_cast<uint32_t>(tris.size());
    std::vector<uint8_t> visited(triCount, 0u);
    std::vector<uint32_t> vertStamp(vertCount, 0u);
    std::vector<uint8_t> vertLocalIdx(vertCount, 0u);
    uint32_t currentStamp = 1u;

    uint32_t remaining = triCount;
    uint32_t scanCursor = 0u;
    std::vector<uint32_t> clusterVerts;
    clusterVerts.reserve(maxVertices);
    std::vector<uint32_t> candidateTris;
    std::vector<uint32_t> candStamp(triCount, 0u);
    uint32_t curCandStamp = 1u;

    while (remaining > 0u) {
        while (scanCursor < triCount && visited[scanCursor] != 0u) {
            ++scanCursor;
        }
        if (scanCursor >= triCount) break;

        ++currentStamp;
        clusterVerts.clear();
        candidateTris.clear();

        const uint32_t vertStart = static_cast<uint32_t>(dst.vertexIndices.size());
        const uint32_t triStart = static_cast<uint32_t>(dst.packedTriangles.size());
        uint32_t clusterTriCount = 0u;
        Vec3f clusterCentroidSum{};
        Vec3f clusterNormSum{};

        auto addTriangleToCluster = [&](uint32_t tid) {
            visited[tid] = 1u;
            --remaining;
            const TriInfo& tr = tris[tid];
            const uint32_t vi[3] = {tr.i0, tr.i1, tr.i2};
            uint8_t li[3] = {0, 0, 0};

            for (int k = 0; k < 3; ++k) {
                const uint32_t v = vi[k];
                if (vertStamp[v] != currentStamp) {
                    vertStamp[v] = currentStamp;
                    const uint8_t local = static_cast<uint8_t>(clusterVerts.size());
                    vertLocalIdx[v] = local;
                    clusterVerts.push_back(v + baseVertexOffset);
                    dst.vertexIndices.push_back(v + baseVertexOffset);

                    for (uint32_t adj : vertToTris[v]) {
                        if (visited[adj] == 0u && candStamp[adj] != curCandStamp) {
                            candStamp[adj] = curCandStamp;
                            candidateTris.push_back(adj);
                        }
                    }
                }
                li[k] = vertLocalIdx[v];
            }

            const uint32_t packed = static_cast<uint32_t>(li[0]) |
                                    (static_cast<uint32_t>(li[1]) << 8u) |
                                    (static_cast<uint32_t>(li[2]) << 16u);
            dst.packedTriangles.push_back(packed);
            ++clusterTriCount;
            clusterCentroidSum = clusterCentroidSum + tr.centroid;
            if (tr.validNormal) {
                clusterNormSum = clusterNormSum + tr.normal;
            }
        };

        ++curCandStamp;
        addTriangleToCluster(scanCursor);

        while (clusterTriCount < maxTriangles && remaining > 0u) {
            const Vec3f avgCenter = clusterCentroidSum * (1.0f / static_cast<float>(clusterTriCount));
            const Vec3f avgNorm = NormalizeSafe(clusterNormSum);

            uint32_t bestTri = std::numeric_limits<uint32_t>::max();
            float bestScore = std::numeric_limits<float>::lowest();

            // 1. 优先从共享顶点的邻接候选中贪心选择（空间紧凑 + 高顶点复用 + 法线聚簇）
            for (uint32_t tid : candidateTris) {
                if (visited[tid] != 0u) continue;
                const TriInfo& tr = tris[tid];
                uint32_t needed = 0u;
                if (vertStamp[tr.i0] != currentStamp) ++needed;
                if (vertStamp[tr.i1] != currentStamp) ++needed;
                if (vertStamp[tr.i2] != currentStamp) ++needed;
                if (clusterVerts.size() + needed > maxVertices) continue;

                const float sharedBonus = static_cast<float>(3u - needed) * 4.0f;
                const float distPenalty = Length(tr.centroid - avgCenter) * 0.6f;
                const float normBonus =
                    (tr.validNormal && LengthSq(avgNorm) > 0.5f) ? Dot(tr.normal, avgNorm) * 0.75f : 0.0f;
                const float score = sharedBonus - distPenalty + normBonus;
                if (score > bestScore) {
                    bestScore = score;
                    bestTri = tid;
                }
            }

            // 2. 若邻接候选已耗尽但簇尚有余量（例如立方体独立法线面或非连通子块），选取质心最近的可容纳三角形
            if (bestTri == std::numeric_limits<uint32_t>::max() &&
                clusterVerts.size() + 3u <= maxVertices) {
                float bestDist2 = std::numeric_limits<float>::max();
                for (uint32_t tid = scanCursor; tid < triCount; ++tid) {
                    if (visited[tid] != 0u) continue;
                    const TriInfo& tr = tris[tid];
                    uint32_t needed = 0u;
                    if (vertStamp[tr.i0] != currentStamp) ++needed;
                    if (vertStamp[tr.i1] != currentStamp) ++needed;
                    if (vertStamp[tr.i2] != currentStamp) ++needed;
                    if (clusterVerts.size() + needed > maxVertices) continue;

                    const float d2 = LengthSq(tr.centroid - avgCenter);
                    if (d2 < bestDist2) {
                        bestDist2 = d2;
                        bestTri = tid;
                    }
                }
            }

            if (bestTri == std::numeric_limits<uint32_t>::max()) break;
            addTriangleToCluster(bestTri);
        }

        MeshletGpuDesc desc{};
        desc.vertexOffset = vertStart;
        desc.vertexCount = static_cast<uint32_t>(clusterVerts.size());
        desc.triangleOffset = triStart;
        desc.triangleCount = clusterTriCount;
        ComputeMeshletBounds(desc, vertices, clusterVerts, dst.packedTriangles, triStart,
                             clusterTriCount, baseVertexOffset);
        dst.meshlets.push_back(desc);
        ++outMeshletCount;
    }
}

}  // namespace renderer::assets
