#version 450
#extension GL_EXT_samplerless_texture_functions : require

struct GpuTerrainPatch {
    vec4 minXZSizeMorph; // x = patchMinX, y = patchMinZ, z = patchWorldSize, w = morphFactor [0..1]
    vec4 lodBoundsY;     // x = patchIndex, y = lodLevel, z = minY, w = maxY
};

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 viewProj;
    vec4 cameraPosAndTime;
    vec4 lightDirAndAmbient;
    mat4 invViewProj;
    vec4 invViewportAndFlags;
    uvec4 bindlessSlots;
    mat4 prevViewProj;
    vec4 hizParams;
    vec4 jitterAndPrevJitter;
    uvec4 extraSlots;
    vec4 lightingParams;
    vec4 reserved[4];
} uCam;

layout(set = 0, binding = 1) uniform TerrainUBO {
    vec4 originSizeRes;     // x = originX, y = originZ, z = worldSizeXZ, w = gridRes
    vec4 heightWaterWind;   // x = minY, y = maxY, z = waterLevel, w = windSpeed
    vec4 foliageTimeDebug;  // x = foliageDensity, y = timeSec, z = debugMode, w = sunDayFactor
    vec4 sunColorWindAngle; // rgb = sunColor, w = windAngleRad
    vec4 frustumPlanes[6];
} uTerr;

layout(set = 0, binding = 2) uniform texture2D tHeightMap;

layout(std430, set = 0, binding = 3) readonly buffer VisiblePatchBuffer {
    GpuTerrainPatch visiblePatches[];
};

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outWorldNormal;
layout(location = 2) out vec2 outTerrainUv;
layout(location = 3) out vec2 outLodMorph; // x = lodLevel, y = morphK

const uint kCells = 16u;

// Exact barycentric triangle height sampling matching CPU PhysicsWorld HeightField 1:1 (ENG-C-12)
float SampleExactHeight(vec2 worldXZ) {
    float worldSize = max(uTerr.originSizeRes.z, 16.0);
    int res = max(int(uTerr.originSizeRes.w + 0.5), 2);
    int resM1 = res - 1;
    vec2 norm = (worldXZ - uTerr.originSizeRes.xy) / worldSize + vec2(0.5);
    vec2 g = clamp(norm, vec2(0.0), vec2(1.0)) * float(resM1);
    int ix = min(int(floor(g.x)), resM1 - 1);
    int iz = min(int(floor(g.y)), resM1 - 1);
    float fx = clamp(g.x - float(ix), 0.0, 1.0);
    float fz = clamp(g.y - float(iz), 0.0, 1.0);

    float h00 = texelFetch(tHeightMap, ivec2(ix, iz), 0).r;
    float h10 = texelFetch(tHeightMap, ivec2(ix + 1, iz), 0).r;
    float h01 = texelFetch(tHeightMap, ivec2(ix, iz + 1), 0).r;
    float h11 = texelFetch(tHeightMap, ivec2(ix + 1, iz + 1), 0).r;

    // Diagonal split (0,0)-(1,1) matching quad triangulation:
    // tri 0: (0,0)-(1,0)-(1,1) where fx >= fz; tri 1: (0,0)-(1,1)-(0,1) where fx < fz
    if (fx >= fz) {
        return h00 + fx * (h10 - h00) + fz * (h11 - h10);
    }
    return h00 + fz * (h01 - h00) + fx * (h11 - h01);
}

vec3 SampleSmoothNormal(vec2 worldXZ) {
    float worldSize = max(uTerr.originSizeRes.z, 16.0);
    float resM1 = max(uTerr.originSizeRes.w - 1.0, 1.0);
    float stepW = worldSize / resM1;
    float hL = SampleExactHeight(worldXZ - vec2(stepW, 0.0));
    float hR = SampleExactHeight(worldXZ + vec2(stepW, 0.0));
    float hD = SampleExactHeight(worldXZ - vec2(0.0, stepW));
    float hU = SampleExactHeight(worldXZ + vec2(0.0, stepW));
    return normalize(vec3(hL - hR, 2.0 * stepW, hD - hU));
}

void main() {
    GpuTerrainPatch p = visiblePatches[uint(gl_InstanceIndex)];
    uint vIdx = uint(gl_VertexIndex);
    uint quadIdx = vIdx / 6u;
    uint corner = vIdx % 6u;

    uint qx = quadIdx % kCells;
    uint qz = quadIdx / kCells;

    // Exact triangulation matching SampleExactHeight: (0,0)-(1,0)-(1,1) and (0,0)-(1,1)-(0,1)
    uint ox = (corner == 1u || corner == 2u || corner == 4u) ? 1u : 0u;
    uint oz = (corner == 2u || corner == 4u || corner == 5u) ? 1u : 0u;

    vec2 gridPt = vec2(float(qx + ox), float(qz + oz));

    // CDLOD smooth vertex morph: odd vertices glide smoothly toward even coarse grid nodes
    float morphK = p.minXZSizeMorph.w;
    vec2 fracOdd = mod(gridPt, vec2(2.0));
    vec2 morphedPt = gridPt - fracOdd * morphK;

    vec2 worldXZ = p.minXZSizeMorph.xy + (morphedPt / float(kCells)) * p.minXZSizeMorph.z;
    float worldY = SampleExactHeight(worldXZ);
    vec3 normal = SampleSmoothNormal(worldXZ);

    vec3 worldPos = vec3(worldXZ.x, worldY, worldXZ.y);
    float worldSize = max(uTerr.originSizeRes.z, 16.0);
    vec2 uv = (worldXZ - uTerr.originSizeRes.xy) / worldSize + vec2(0.5);

    outWorldPos = worldPos;
    outWorldNormal = normal;
    outTerrainUv = uv;
    outLodMorph = vec2(p.lodBoundsY.y, morphK);
    gl_Position = uCam.viewProj * vec4(worldPos, 1.0);
}
