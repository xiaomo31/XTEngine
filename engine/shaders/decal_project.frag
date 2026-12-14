#version 450

// M27 / E14: Screen-Space Depth-Projected OBB Decals Fragment Shader
// Reconstructs world position from read-only scene depth, transforms to decal local space [-0.5, 0.5]^3,
// applies surface-slope attenuation, and renders WetFootprint / DockPuddle / RockMoss / GlowingRune.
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

layout(set = 0, binding = 1) uniform DecalUBO {
    vec4 params;      // x = decalCount, y = timeSec, z = debugMode, w = dayFactor
    vec4 sunColor;    // rgb = sunColor, w = pad
} uDecal;

struct DecalGpu {
    mat4 model;
    mat4 invModel;
    vec4 tintAndAlpha;     // rgb = linear tint, w = effective opacity
    vec4 typeFadeRough;    // x = type, y = roughnessOverride, z = ageSec, w = pad
};

layout(std430, set = 0, binding = 2) readonly buffer DecalBuf {
    DecalGpu decals[];
} bDecals;

layout(set = 0, binding = 3) uniform texture2D tSceneDepth;
layout(set = 0, binding = 4) uniform sampler sClamp;

layout(location = 0) flat in uint inDecalIndex;
layout(location = 0) out vec4 outHdrColor;

float Hash21(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.5);
    return fract(p.x * p.y);
}

float ValueNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash21(i), Hash21(i + vec2(1.0, 0.0)), f.x),
               mix(Hash21(i + vec2(0.0, 1.0)), Hash21(i + vec2(1.0, 1.0)), f.x), f.y);
}

vec3 ReconstructWorldPos(vec2 uv, float depthZ) {
    vec4 ndc = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depthZ, 1.0);
    vec4 wh = uCam.invViewProj * ndc;
    return wh.xyz / max(abs(wh.w), 1e-6) * (wh.w < 0.0 ? -1.0 : 1.0);
}

void main() {
    vec2 screenUv = gl_FragCoord.xy * uCam.invViewportAndFlags.xy;
    ivec2 depthSize = textureSize(sampler2D(tSceneDepth, sClamp), 0);
    ivec2 px = clamp(ivec2(gl_FragCoord.xy), ivec2(0), max(depthSize - ivec2(1), ivec2(0)));
    float depthZ = texelFetch(sampler2D(tSceneDepth, sClamp), px, 0).r;
    if (depthZ >= 0.9995) {
        discard;
    }

    vec3 worldPos = ReconstructWorldPos(screenUv, depthZ);
    DecalGpu dec = bDecals.decals[inDecalIndex];
    vec3 localP = (dec.invModel * vec4(worldPos, 1.0)).xyz;
    if (abs(localP.x) > 0.5 || abs(localP.y) > 0.5 || abs(localP.z) > 0.5) {
        discard;
    }

    // Surface normal from screen-space derivatives of reconstructed world position
    vec3 dpdx = dFdx(worldPos);
    vec3 dpdy = dFdy(worldPos);
    vec3 crossN = cross(dpdx, dpdy);
    float crossLen = length(crossN);
    vec3 surfN = (crossLen > 1e-6) ? (crossN / crossLen) : vec3(0.0, 1.0, 0.0);
    vec3 decalUp = normalize(dec.model[1].xyz);
    if (dot(surfN, decalUp) < 0.0) surfN = -surfN;

    float slopeFade = smoothstep(0.18, 0.55, abs(dot(surfN, decalUp)));
    float vertFade = 1.0 - smoothstep(0.30, 0.50, abs(localP.y));
    float baseAlpha = dec.tintAndAlpha.w * slopeFade * vertFade;
    if (baseAlpha <= 0.005) {
        discard;
    }

    vec2 uv = localP.xz * 2.0;  // [-1, 1]^2 in decal footprint plane
    uint dType = uint(dec.typeFadeRough.x + 0.5);
    float rough = clamp(dec.typeFadeRough.y, 0.04, 1.0);
    float timeSec = uDecal.params.y;
    float dayF = clamp(uDecal.params.w, 0.08, 1.0);
    uint debugMode = uint(uCam.reserved[0].x + 0.5);

    vec3 V = normalize(uCam.cameraPosAndTime.xyz - worldPos);
    vec3 L = normalize(uCam.lightDirAndAmbient.xyz);
    vec3 H = normalize(L + V);
    float NdotL = max(dot(surfN, L), 0.0);
    float NdotH = max(dot(surfN, H), 0.0);
    float NdotV = max(dot(surfN, V), 0.001);

    float mask = 0.0;
    vec3 color = dec.tintAndAlpha.rgb;
    vec3 emissive = vec3(0.0);

    if (dType == 0u) {
        // WetFootprint: crisp boot/sandal sole + heel impression with raised wet sand rim
        vec2 pFore = (uv - vec2(0.0, 0.24)) / vec2(0.46, 0.52);
        vec2 pHeel = (uv - vec2(0.0, -0.44)) / vec2(0.36, 0.34);
        float dFore = length(pFore);
        float dHeel = length(pHeel);
        float foreMask = 1.0 - smoothstep(0.72, 1.02, dFore);
        float heelMask = 1.0 - smoothstep(0.70, 1.02, dHeel);
        mask = max(foreMask, heelMask);
        float rim = smoothstep(0.60, 0.92, min(dFore, dHeel)) * mask;
        vec3 wetSand = dec.tintAndAlpha.rgb * (0.48 + 0.35 * rim);
        // Glossy wet sheen inside compressed footprint
        float specPow = mix(48.0, 12.0, rough);
        float wetSpec = pow(NdotH, specPow) * (1.0 - rough) * 0.45 * NdotL;
        color = wetSand * (uDecal.sunColor.rgb * (1.6 * dayF * NdotL) + vec3(0.28, 0.34, 0.42) * dayF) +
                uDecal.sunColor.rgb * (wetSpec * dayF);
    } else if (dType == 1u) {
        // DockPuddle: organic glossy rainwater / seawater puddle with subtle sky Fresnel reflection
        float n1 = ValueNoise(uv * 2.6 + vec2(3.1, 7.4));
        float n2 = ValueNoise(uv * 5.8 - vec2(2.3, 4.1));
        float radial = length(uv) + (n1 - 0.5) * 0.38 + (n2 - 0.5) * 0.14;
        mask = 1.0 - smoothstep(0.55, 0.92, radial);
        float omv = clamp(1.0 - NdotV, 0.0, 1.0);
        float fresnel = 0.04 + 0.72 * (omv * omv * omv);
        vec3 skyRefl = mix(vec3(0.08, 0.14, 0.26), vec3(0.55, 0.64, 0.78), dayF);
        float spec = pow(NdotH, 96.0) * NdotL * 1.4;
        color = mix(dec.tintAndAlpha.rgb * (0.35 * dayF + 0.05), skyRefl, fresnel) +
                uDecal.sunColor.rgb * (spec * dayF);
    } else if (dType == 2u) {
        // RockMoss: organic coastal moss clinging to rocky surfaces
        float n1 = ValueNoise(uv * 3.4 + worldPos.xz * 0.4);
        float n2 = ValueNoise(uv * 8.2 - worldPos.xz * 0.7);
        float radial = length(uv);
        mask = (1.0 - smoothstep(0.45, 0.96, radial)) * smoothstep(0.28, 0.72, n1 * 0.68 + n2 * 0.32);
        vec3 mossCol = mix(dec.tintAndAlpha.rgb * 0.65, dec.tintAndAlpha.rgb * 1.35, n2);
        color = mossCol * (uDecal.sunColor.rgb * (2.2 * dayF * NdotL) + vec3(0.22, 0.32, 0.20) * dayF);
    } else {
        // GlowingRune: ancient harbor compass rune with pulsing HDR golden-cyan emissive rings
        float r = length(uv);
        float ang = atan(uv.y, uv.x);
        float outerRing = 1.0 - smoothstep(0.035, 0.075, abs(r - 0.78));
        float innerRing = 1.0 - smoothstep(0.030, 0.065, abs(r - 0.44));
        float spokes = (1.0 - smoothstep(0.05, 0.12, abs(sin(ang * 4.0)))) *
                       smoothstep(0.18, 0.28, r) * (1.0 - smoothstep(0.76, 0.84, r));
        float centerStar = 1.0 - smoothstep(0.14, 0.24, r);
        float glow = clamp(outerRing + innerRing + spokes * 0.85 + centerStar * 0.9, 0.0, 1.0);
        float softHalo = (1.0 - smoothstep(0.2, 0.96, r)) * 0.24;
        mask = clamp(glow + softHalo, 0.0, 1.0);
        float pulse = 0.80 + 0.28 * sin(timeSec * 2.8 + r * 6.0);
        color = dec.tintAndAlpha.rgb * 0.35;
        emissive = dec.tintAndAlpha.rgb * (glow * 3.2 + softHalo * 0.8) * pulse;
    }

    float finalAlpha = clamp(mask * baseAlpha, 0.0, 1.0);
    if (finalAlpha <= 0.005) {
        discard;
    }

    // 23rd Debug View (WAKE): highlight projected decal footprints in vivid diagnostic colors
    if (debugMode == 22u) {
        vec3 dbgCol = (dType == 0u) ? vec3(1.0, 0.22, 0.82)
                    : ((dType == 1u) ? vec3(0.18, 0.72, 1.0)
                    : ((dType == 2u) ? vec3(0.32, 1.0, 0.26) : vec3(1.0, 0.88, 0.14)));
        outHdrColor = vec4(dbgCol, clamp(max(finalAlpha, 0.55) * mask, 0.0, 1.0));
        return;
    }

    outHdrColor = vec4(color + emissive, finalAlpha);
}
