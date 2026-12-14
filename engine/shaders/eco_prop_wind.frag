#version 450

// M27 / E14: Island Ecology Props Fragment Shader (Bark, Backlit SSS Palm/Pine Canopy & Basalt Rock)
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

layout(set = 0, binding = 1) uniform EcoPropUBO {
    vec4 frustumPlanes[6];
    vec4 camPosAndCounts;
    vec4 lodAndWind;
    vec4 windSunDebug;           // x = windAngleRad, y = dayFactor, z = debugMode, w = hizEnabled
    vec4 sunColorAndWater;       // rgb = sunColor, w = waterLevel
    uvec4 bucketIndexCounts[2];
    uvec4 bucketFirstIndices[2];
    ivec4 bucketVertexOffsets[2];
    mat4 viewProj;
    vec4 hizParams;
} uEco;

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inWorldNormal;
layout(location = 2) in vec4 inPropInfo;  // x = partId, y = kind, z = lod, w = heightWindWeight

layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;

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

void main() {
    vec3 N = normalize(inWorldNormal);
    if (!gl_FrontFacing) N = -N;

    uint debugMode = uint(uCam.reserved[0].x + 0.5);
    float partId = inPropInfo.x;
    float kind = inPropInfo.y;
    float lod = inPropInfo.z;
    float windWeight = inPropInfo.w;

    // 23rd Debug View (WAKE): visualize EcoProp LOD0 (emerald), LOD1 (amber), and Basalt Rocks (teal)
    if (debugMode == 22u) {
        vec3 Ldbg = normalize(uCam.lightDirAndAmbient.xyz);
        float ndl = 0.45 + 0.55 * max(dot(N, Ldbg), 0.0);
        vec3 col = (kind > 1.5) ? vec3(0.14, 0.82, 0.88)
                                : ((lod < 0.5) ? vec3(0.18, 0.92, 0.36) : vec3(0.98, 0.72, 0.16));
        outHdrColor = vec4(col * ndl, 1.0);
        return;
    }

    vec3 toCam = uCam.cameraPosAndTime.xyz - inWorldPos;
    float dist = length(toCam);
    vec3 V = toCam / max(dist, 1e-5);
    vec3 L = normalize(uCam.lightDirAndAmbient.xyz);
    float dayF = clamp(uEco.windSunDebug.y, 0.06, 1.0);

    float nMicro = ValueNoise(inWorldPos.xz * 2.4 + vec2(inWorldPos.y * 1.9));
    vec3 albedo;
    float roughness = 0.82;
    float sssWeight = 0.0;

    if (partId < 0.5) {
        // Tree trunk bark: ringed warm palm trunk vs darker coastal pine cedar bark
        float rings = 0.5 + 0.5 * sin(inWorldPos.y * 14.0 + nMicro * 2.4);
        vec3 palmBark = mix(vec3(0.24, 0.17, 0.11), vec3(0.36, 0.27, 0.18), rings * 0.7 + nMicro * 0.3);
        vec3 pineBark = mix(vec3(0.15, 0.10, 0.07), vec3(0.24, 0.17, 0.12), nMicro);
        albedo = (kind < 0.5) ? palmBark : pineBark;
        roughness = 0.90;
    } else if (partId < 1.5) {
        // Tropical palm fronds: lush sunlit tropical green with warm tips
        albedo = mix(vec3(0.08, 0.28, 0.06), vec3(0.24, 0.46, 0.10), clamp(windWeight * 0.65 + nMicro * 0.35, 0.0, 1.0));
        roughness = 0.58;
        sssWeight = 0.55;
    } else if (partId < 2.5) {
        // Coastal pine evergreen canopy
        albedo = mix(vec3(0.05, 0.18, 0.07), vec3(0.13, 0.30, 0.11), clamp(windWeight * 0.55 + nMicro * 0.45, 0.0, 1.0));
        roughness = 0.72;
        sssWeight = 0.32;
    } else if (partId < 3.5) {
        // Volcanic coastal basalt rock with subtle emerald lichen/moss on upward slopes + wet shoreline darkening
        float relH = inWorldPos.y - uEco.sunColorAndWater.w;
        float wetMask = 1.0 - smoothstep(0.05, 0.65, relH);
        vec3 basalt = mix(vec3(0.14, 0.14, 0.15), vec3(0.29, 0.26, 0.24), nMicro);
        float mossMask = smoothstep(0.62, 0.88, N.y) * smoothstep(0.7, 2.2, relH) * smoothstep(0.35, 0.75, nMicro);
        albedo = mix(basalt, vec3(0.12, 0.25, 0.09), mossMask * 0.65);
        albedo = mix(albedo, albedo * 0.52, wetMask * 0.75);
        roughness = mix(0.78, 0.22, wetMask);
    } else {
        // Tropical coconuts / woody crown detail
        albedo = mix(vec3(0.22, 0.14, 0.07), vec3(0.34, 0.22, 0.11), nMicro);
        roughness = 0.68;
    }

    float NdotL = max(dot(N, L), 0.0);
    float NdotV = max(dot(N, V), 0.001);
    vec3 H = normalize(L + V);
    float NdotH = max(dot(N, H), 0.0);
    float VdotH = max(dot(V, H), 0.0);
    float a = max(roughness * roughness, 0.06);
    float a2 = a * a;
    float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float D = a2 / max(kPi * denom * denom, 1e-5);
    float omv = clamp(1.0 - VdotH, 0.0, 1.0);
    float omv2 = omv * omv;
    float F = 0.04 + 0.96 * (omv2 * omv2 * omv);
    vec3 spec = vec3(D * F * 0.25);

    vec3 sunRad = uEco.sunColorAndWater.rgb * (3.0 * dayF);
    vec3 direct = ((1.0 - F) * albedo / kPi + spec) * sunRad * NdotL;

    // Backlit warm foliage subsurface translucency (SSS)
    if (sssWeight > 0.01) {
        float back = clamp(dot(V, -L + N * 0.35), 0.0, 1.0);
        float back3 = back * back * back;
        direct += albedo * vec3(0.95, 1.05, 0.42) * sunRad * (back3 * sssWeight * 0.85);
    }

    float sunsetBand = clamp(1.0 - abs(L.y - 0.14) * 3.8, 0.0, 1.0);
    vec3 skyAmb = mix(vec3(0.08, 0.14, 0.26), vec3(0.38, 0.48, 0.66), dayF);
    skyAmb = mix(skyAmb, vec3(0.62, 0.36, 0.24), sunsetBand * 0.55);
    vec3 gndAmb = mix(vec3(0.04, 0.05, 0.06), vec3(0.16, 0.14, 0.11), dayF);
    // Subtle ground-to-crown ambient occlusion gradient on foliage
    float crownAo = (partId < 2.5) ? (0.62 + 0.38 * clamp(windWeight, 0.0, 1.0)) : 1.0;
    vec3 color = direct + albedo * mix(gndAmb, skyAmb, N.y * 0.5 + 0.5) * (0.85 * crownAo);

    if (dist > 22.0) {
        float fogF = 1.0 - exp(-(dist - 22.0) * 0.0065);
        vec3 horizonHaze = mix(vec3(0.06, 0.09, 0.16), vec3(0.52, 0.58, 0.68), dayF);
        horizonHaze = mix(horizonHaze, vec3(0.86, 0.48, 0.26), sunsetBand * 0.65);
        color = mix(color, horizonHaze, clamp(fogF, 0.0, 0.65));
    }

    outHdrColor = vec4(color, 1.0);
}
