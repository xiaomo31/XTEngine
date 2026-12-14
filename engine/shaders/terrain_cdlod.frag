#version 450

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
layout(set = 0, binding = 4) uniform texture2D tShadowAo;
layout(set = 0, binding = 5) uniform sampler sClampLinear;

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inWorldNormal;
layout(location = 2) in vec2 inTerrainUv;
layout(location = 3) in vec2 inLodMorph;

layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;

float Hash21(vec2 p) {
    p = fract(p * vec2(234.34, 435.345));
    p += dot(p, p + 34.23);
    return fract(p.x * p.y);
}

float ValueNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = Hash21(i);
    float b = Hash21(i + vec2(1.0, 0.0));
    float c = Hash21(i + vec2(0.0, 1.0));
    float d = Hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// Analytical value noise + exact spatial derivatives (replaces 5 separate ValueNoise calls!)
vec3 ValueNoiseDeriv(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = Hash21(i);
    float b = Hash21(i + vec2(1.0, 0.0));
    float c = Hash21(i + vec2(0.0, 1.0));
    float d = Hash21(i + vec2(1.0, 1.0));
    float k1 = b - a;
    float k2 = c - a;
    float k3 = a - b - c + d;
    float val = a + k1 * u.x + k2 * u.y + k3 * u.x * u.y;
    vec2 deriv = du * vec2(k1 + k3 * u.y, k2 + k3 * u.x);
    return vec3(val, deriv);
}

float FbmDetail(vec2 p) {
    float s = 0.65 * ValueNoise(p);
    s += 0.35 * ValueNoise(p * 2.07 + vec2(13.7, 7.3));
    return s;
}

void main() {
    vec3 N = normalize(inWorldNormal);
    vec3 toCam = uCam.cameraPosAndTime.xyz - inWorldPos;
    float dist = length(toCam);
    vec3 V = toCam / max(dist, 1e-5);
    vec3 L = normalize(uCam.lightDirAndAmbient.xyz);
    float waterY = uTerr.heightWaterWind.z;
    float relH = inWorldPos.y - waterY;

    // Multi-scale procedural micro-detail + analytical normal relief (3 noise evals vs 9!)
    float nCoarse = FbmDetail(inWorldPos.xz * 0.14);
    vec3 fineNd = ValueNoiseDeriv(inWorldPos.xz * 2.1);
    float nFine = fineNd.x;

    // Perturb shading normal analytically for tactile rocky/sandy relief
    N = normalize(N + vec3(fineNd.y, 0.0, fineNd.z) * 0.24);

    // 4-Layer Altitude & Slope Splatting Weights:
    //  Layer 0: Wet coastal sand (darkened glossy shoreline band linked to OceanComponent::waterLevel)
    //  Layer 1: Warm dry tropical beach sand
    //  Layer 2: Sunlit emerald island grass meadow
    //  Layer 3: Steep volcanic basalt cliff rock
    float wWet = 1.0 - smoothstep(0.10, 0.72, relH);
    float wGrassAlt = smoothstep(1.15, 2.35, relH) * (1.0 - smoothstep(9.2, 12.2, relH));
    float slopeFlat = smoothstep(0.68, 0.86, N.y);
    float wGrass = wGrassAlt * slopeFlat * (1.0 - wWet);
    float wRock = clamp((1.0 - smoothstep(0.60, 0.82, N.y)) + smoothstep(8.2, 11.5, relH), 0.0, 1.0) * (1.0 - wWet * 0.7);
    float wSand = max(0.0, 1.0 - wWet - wGrass - wRock);
    float wSum = max(wWet + wSand + wGrass + wRock, 1e-4);
    wWet /= wSum;
    wSand /= wSum;
    wGrass /= wSum;
    wRock /= wSum;

    // DebugViewMode::Terrain (#22): topographic contour lines + 4-layer biome tint + LOD indicator
    uint camDebugMode = uint(uCam.reserved[0].x + 0.5);
    if (uTerr.foliageTimeDebug.z > 0.5) {
        vec3 splatCol = wWet * vec3(0.08, 0.42, 0.72) +
                        wSand * vec3(0.95, 0.82, 0.38) +
                        wGrass * vec3(0.18, 0.84, 0.32) +
                        wRock * vec3(0.68, 0.42, 0.30);
        float contour = abs(fract(inWorldPos.y * 0.5) - 0.5);
        float lineMask = 1.0 - smoothstep(0.02, 0.06, contour);
        vec3 lodTint = (inLodMorph.x < 0.5) ? vec3(0.2, 1.0, 0.4)
                     : ((inLodMorph.x < 1.5) ? vec3(1.0, 0.85, 0.2) : vec3(0.3, 0.6, 1.0));
        vec3 dbg = mix(splatCol, lodTint, 0.22);
        dbg = mix(dbg, vec3(0.04, 0.06, 0.08), lineMask * 0.65);
        outHdrColor = vec4(dbg, 1.0);
        return;
    }
    if (camDebugMode == 22u) {
        // M27 WAKE diagnostic view: muted contour slate so bright wake/ecoprop/decals stand out
        float contour = abs(fract(inWorldPos.y * 0.5) - 0.5);
        float lineMask = 1.0 - smoothstep(0.02, 0.06, contour);
        vec3 slate = mix(vec3(0.08, 0.10, 0.13), vec3(0.16, 0.20, 0.25), lineMask * 0.65);
        outHdrColor = vec4(slate, 1.0);
        return;
    }

    // Physical linear PBR albedo & roughness per terrain biome (lazy rock strata eval)
    vec3 wetSandCol = mix(vec3(0.19, 0.15, 0.10), vec3(0.26, 0.21, 0.14), nFine);
    vec3 drySandCol = mix(vec3(0.66, 0.55, 0.37), vec3(0.76, 0.64, 0.44), nCoarse * 0.7 + nFine * 0.3);
    vec3 grassCol = mix(vec3(0.11, 0.27, 0.08), vec3(0.24, 0.40, 0.12), nCoarse * 0.65 + nFine * 0.35);
    vec3 rockCol = vec3(0.22, 0.20, 0.18);
    if (wRock > 0.01) {
        float rockStrata = ValueNoise(vec2(inWorldPos.x * 0.25 + inWorldPos.z * 0.25, inWorldPos.y * 1.4));
        rockCol = mix(vec3(0.16, 0.15, 0.14), vec3(0.32, 0.28, 0.24), rockStrata * 0.75 + nFine * 0.25);
    }

    vec3 albedo = wWet * wetSandCol + wSand * drySandCol + wGrass * grassCol + wRock * rockCol;
    float roughness = wWet * 0.20 + wSand * 0.86 + wGrass * 0.88 + wRock * 0.78;
    float f0 = mix(0.04, 0.065, wWet);

    // Direct GGX Sun + Sky Hemisphere Ambient
    float NdotL = max(dot(N, L), 0.0);
    float NdotV = max(dot(N, V), 0.001);
    vec3 H = normalize(L + V);
    float NdotH = max(dot(N, H), 0.0);
    float VdotH = max(dot(V, H), 0.0);

    float a = max(roughness * roughness, 0.04);
    float a2 = a * a;
    float dDenom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float D = a2 / max(kPi * dDenom * dDenom, 1e-5);
    float omvh = clamp(1.0 - VdotH, 0.0, 1.0);
    float omvh2 = omvh * omvh;
    float F = f0 + (1.0 - f0) * (omvh2 * omvh2 * omvh);
    float k = (roughness + 1.0) * (roughness + 1.0) * 0.125;
    float G = (NdotV / (NdotV * (1.0 - k) + k)) * (NdotL / (NdotL * (1.0 - k) + k));
    vec3 spec = vec3((D * F * G) / max(4.0 * NdotV * NdotL, 1e-4));

    float dayF = clamp(uTerr.foliageTimeDebug.w, 0.06, 1.0);

    // M27 / E14: CDLOD Terrain Shadow Fusion (6-step analytical heightfield horizon self-shadow + CSM/RT shadow)
    float sunVis = 1.0;
    if (NdotL > 0.01 && L.y > 0.02 && relH > -0.30) {
        float xzLen = length(L.xz);
        if (xzLen > 1e-4) {
            vec2 sunStepDir = L.xz / xzLen;
            float sunSlope = L.y / xzLen;
            float worldSize = max(uTerr.originSizeRes.z, 1.0);
            float invWorldSize = 1.0 / worldSize;
            int hRes = max(int(uTerr.originSizeRes.w + 0.5), 2);
            float hMaxIdx = float(hRes - 1);
            float maxOcc = 0.0;
            const float kSteps[6] = float[6](1.8, 4.2, 7.8, 13.0, 20.0, 30.0);
            for (int si = 0; si < 6; ++si) {
                float dStep = kSteps[si];
                vec2 sUv = inTerrainUv + sunStepDir * (dStep * invWorldSize);
                if (sUv.x < 0.005 || sUv.x > 0.995 || sUv.y < 0.005 || sUv.y > 0.995) break;
                ivec2 hc = clamp(ivec2(sUv * hMaxIdx + vec2(0.5)), ivec2(0), ivec2(hRes - 1));
                float hSample = texelFetch(sampler2D(tHeightMap, sClampLinear), hc, 0).r;
                float rayY = inWorldPos.y + dStep * sunSlope + 0.08;
                float occ = clamp((hSample - rayY) / max(dStep * 0.14, 0.35), 0.0, 1.0);
                maxOcc = max(maxOcc, occ);
            }
            sunVis *= mix(1.0, 0.16, maxOcc);
        }
    }
    if (uCam.invViewportAndFlags.w > 0.5) {
        vec2 screenUv = gl_FragCoord.xy * uCam.invViewportAndFlags.xy;
        float extShadow = textureLod(sampler2D(tShadowAo, sClampLinear), screenUv, 0.0).r;
        sunVis = min(sunVis, mix(0.22, 1.0, extShadow));
    }

    vec3 sunRadiance = uTerr.sunColorWindAngle.rgb * (3.1 * dayF);
    vec3 direct = ((1.0 - F) * albedo / kPi + spec) * sunRadiance * (NdotL * sunVis);

    // Sky/ground hemisphere ambient with subtle sunset warmth
    float sunsetBand = clamp(1.0 - abs(L.y - 0.14) * 3.8, 0.0, 1.0);
    vec3 skyAmb = mix(vec3(0.08, 0.14, 0.26), vec3(0.38, 0.48, 0.66), dayF);
    skyAmb = mix(skyAmb, vec3(0.62, 0.36, 0.24), sunsetBand * 0.55);
    vec3 gndAmb = mix(vec3(0.04, 0.05, 0.06), vec3(0.18, 0.16, 0.13), dayF);
    vec3 ambient = albedo * mix(gndAmb, skyAmb, N.y * 0.5 + 0.5) * 0.85;

    // Underwater subtle seabed absorption tint (visible through OceanPass refraction!)
    vec3 color = direct + ambient;
    if (relH < 0.0) {
        float depthUnder = clamp(-relH, 0.0, 6.0);
        color *= exp(-vec3(0.32, 0.12, 0.08) * depthUnder);
    }

    // Distance aerial perspective haze matching Hillaire sunset atmosphere
    if (dist > 22.0) {
        float fogF = 1.0 - exp(-(dist - 22.0) * 0.0065);
        vec3 horizonHaze = mix(vec3(0.06, 0.09, 0.16), vec3(0.52, 0.58, 0.68), dayF);
        horizonHaze = mix(horizonHaze, vec3(0.86, 0.48, 0.26), sunsetBand * 0.65);
        color = mix(color, horizonHaze, clamp(fogF, 0.0, 0.65));
    }

    outHdrColor = vec4(color, 1.0);
}
