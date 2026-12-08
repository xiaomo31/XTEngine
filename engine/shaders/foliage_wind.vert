#version 450

struct GpuFoliageInst {
    vec4 posScale;   // xyz = world base position, w = height scale
    vec4 normalHash; // xyz = terrain surface normal, w = random hash [0..1]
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
    vec4 originSizeRes;
    vec4 heightWaterWind;   // z = waterLevel, w = windSpeed
    vec4 foliageTimeDebug;  // x = foliageDensity, y = timeSec, z = debugMode, w = sunDayFactor
    vec4 sunColorWindAngle; // rgb = sunColor, w = windAngleRad
    vec4 frustumPlanes[6];
} uTerr;

layout(std430, set = 0, binding = 2) readonly buffer VisibleFoliageBuffer {
    GpuFoliageInst visibleFoliage[];
};

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outBladeUv; // x = across [-1..1], y = height [0..1]
layout(location = 3) out float outHash;

// 15 vertices = 3 crossed tapered grass blades (each blade = 2 base + 1 mid + 1 tip -> 5 vertices?
// Use 3 blades x 5? No: 15 vertices = 5 triangles = 3 blades:
//   Blade 0 & 1 = 2 triangles (lower quad + upper tip), Blade 2 = 1 triangle -> 5 tris = 15 verts!
// Even cleaner: 3 symmetric pointed grass blades, 3 verts each? Better: 5 crossed tapered blades x 3 verts = 15 verts!)
const vec2 kBladeVerts[3] = vec2[3](
    vec2(-1.0, 0.0),
    vec2( 1.0, 0.0),
    vec2( 0.0, 1.0)
);

void main() {
    GpuFoliageInst inst = visibleFoliage[uint(gl_InstanceIndex)];
    uint vIdx = uint(gl_VertexIndex);
    uint bladeIdx = vIdx / 3u;   // 0..4 (5 radial tapered grass blades per tuft!)
    uint corner = vIdx % 3u;     // 0..2

    float hHash = inst.normalHash.w;
    float baseAngle = hHash * 6.2831853 + float(bladeIdx) * 1.2566371; // 72 deg golden star fan
    vec2 dir2 = vec2(cos(baseAngle), sin(baseAngle));
    vec2 side2 = vec2(-dir2.y, dir2.x);

    float height = inst.posScale.w * (0.78 + 0.42 * fract(hHash * 7.31 + float(bladeIdx) * 0.37));
    float halfWidth = 0.068 * (0.85 + 0.30 * fract(hHash * 3.17 + float(bladeIdx) * 0.51));

    vec2 bv = kBladeVerts[corner];
    float tH = bv.y; // 0 at root, 1 at pointed tip

    // Slight natural outward arch per blade + dual-frequency traveling wind gusts linked to weather
    float arch = tH * tH * (0.18 * height);
    float windSpeed = max(uTerr.heightWaterWind.w, 1.0);
    float tSec = uTerr.foliageTimeDebug.y;
    float wAng = uTerr.sunColorWindAngle.w;
    vec2 windDir = vec2(cos(wAng), sin(wAng));

    float gustPhase = dot(inst.posScale.xz, windDir) * 0.24 - tSec * (1.2 + windSpeed * 0.14);
    float flutterPhase = dot(inst.posScale.xz, vec2(-windDir.y, windDir.x)) * 0.9 + tSec * (2.6 + windSpeed * 0.22) + hHash * 6.28;
    float windAmp = clamp(windSpeed * 0.022, 0.06, 0.48) * height;
    float gust = (0.55 + 0.45 * sin(gustPhase)) * windAmp;
    float flutter = sin(flutterPhase) * windAmp * 0.22;
    vec2 windOff = (windDir * gust + vec2(-windDir.y, windDir.x) * flutter) * (tH * tH);

    // Small radial root spread so the 5 blades form a lush natural tuft
    vec2 rootOff = dir2 * (0.045 * (float(bladeIdx) > 0.5 ? 1.0 : 0.35));
    vec3 localPos = vec3(
        rootOff.x + side2.x * (bv.x * halfWidth) + dir2.x * arch + windOff.x,
        tH * height - length(windOff) * 0.22,
        rootOff.y + side2.y * (bv.x * halfWidth) + dir2.y * arch + windOff.y
    );

    vec3 worldPos = inst.posScale.xyz + localPos;
    vec3 bladeNormal = normalize(mix(inst.normalHash.xyz, vec3(dir2.x, 0.72, dir2.y), 0.45));

    outWorldPos = worldPos;
    outNormal = bladeNormal;
    outBladeUv = bv;
    outHash = hHash;
    gl_Position = uCam.viewProj * vec4(worldPos, 1.0);
}
