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

layout(set = 0, binding = 1) uniform OceanUBO {
    vec4 params0;        // x = timeSec, y = windSpeed, z = choppiness, w = waveAmplitude
    vec4 params1;        // x = waterLevel, y = turbidity, z = windDirX, w = windDirZ
    vec4 params2;        // x = patchSizeL, y = detailPatchSizeL, z = skyMode, w = cloudBlend
    vec4 sunColorAndDay; // rgb = physical sun color, w = dayFactor
    vec4 wakeParams;     // x = wakeOriginX, y = wakeOriginZ, z = wakeWorldSize, w = wakeEnabled
} uOcean;

layout(set = 0, binding = 2) uniform texture2D tDisplacement;
layout(set = 0, binding = 3) uniform sampler sWrapLinear;
layout(set = 0, binding = 4) uniform texture2D tNormalFoam;
layout(set = 0, binding = 5) uniform texture2D tOpaqueColor;
layout(set = 0, binding = 6) uniform texture2D tSceneDepth;
layout(set = 0, binding = 7) uniform texture2D tSkyEnv;
layout(set = 0, binding = 8) uniform texture2D tVolClouds;
layout(set = 0, binding = 9) uniform sampler sClampLinear;
layout(set = 0, binding = 10) uniform texture2D tWaterWake;

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inBaseXZ;
layout(location = 2) in float inWaveHeight;

layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;

vec2 Rotate37(vec2 v) {
    return vec2(v.x * 0.7986355 - v.y * 0.6018150, v.x * 0.6018150 + v.y * 0.7986355);
}

vec2 DirToSkyViewUv(vec3 d) {
    float azimuth = atan(d.z, d.x);
    float elevation = asin(clamp(d.y, -1.0, 1.0));
    float u = azimuth / (2.0 * kPi) + 0.5;
    float s = (elevation >= 0.0) ? 1.0 : -1.0;
    float adj = sqrt(clamp(abs(elevation) / (kPi * 0.5), 0.0, 1.0));
    float v = 0.5 + 0.5 * s * adj;
    return vec2(fract(u), clamp(v, 0.002, 0.998));
}

vec2 DirToEquirectUv(vec3 d) {
    float phi = atan(d.z, d.x);
    float theta = acos(clamp(d.y, -1.0, 1.0));
    return vec2(phi / (2.0 * kPi) + 0.5, theta / kPi);
}

vec3 SampleSkyReflection(vec3 dir, vec3 sunDir) {
    vec3 rd = normalize(vec3(dir.x, max(dir.y, 0.015), dir.z));
    float skyMode = uOcean.params2.z;
    if (skyMode > 1.5) {
        vec3 sky = textureLod(sampler2D(tSkyEnv, sClampLinear), DirToSkyViewUv(rd), 0.0).rgb;
        return sky;
    } else if (skyMode > 0.5) {
        return textureLod(sampler2D(tSkyEnv, sClampLinear), DirToEquirectUv(rd), 0.0).rgb;
    }
    vec3 zenith = vec3(0.16, 0.40, 0.85);
    vec3 horizon = vec3(0.68, 0.80, 0.94);
    float upF = pow(clamp(rd.y, 0.0, 1.0), 0.55);
    vec3 env = mix(horizon, zenith, upF);
    float sunCos = max(dot(rd, sunDir), 0.0);
    env += vec3(1.0, 0.85, 0.62) * pow(sunCos, 24.0) * 0.85;
    return env;
}

vec3 ReconstructWorldPos(vec2 uv, float depthZ) {
    vec4 ndc = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depthZ, 1.0);
    vec4 wh = uCam.invViewProj * ndc;
    return wh.xyz / max(abs(wh.w), 1e-6) * (wh.w < 0.0 ? -1.0 : 1.0);
}

float Hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

// Smooth value noise for shoreline foam & fine capillary micro-ripples
float ValueNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = Hash21(i);
    float b = Hash21(i + vec2(1.0, 0.0));
    float c = Hash21(i + vec2(0.0, 1.0));
    float d = Hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// Dual-layer animated underwater caustics (bright focused solar ribbons on submerged geometry)
float EvalCaustics(vec2 xz, float timeSec) {
    vec2 p1 = xz * 1.15 + vec2(timeSec * 0.35, -timeSec * 0.22);
    vec2 p2 = Rotate37(xz * 1.65) + vec2(-timeSec * 0.28, timeSec * 0.41);
    float w1 = abs(sin(p1.x * 2.4 + sin(p1.y * 2.1 + timeSec)) *
                   cos(p1.y * 2.3 - cos(p1.x * 1.9 - timeSec * 0.7)));
    float w2 = abs(sin(p2.x * 2.7 - cos(p2.y * 2.2 + timeSec * 1.1)) *
                   cos(p2.y * 2.5 + sin(p2.x * 2.0 - timeSec * 0.9)));
    float rBase = clamp(1.0 - min(w1, w2), 0.0, 1.0);
    float r2 = rBase * rBase;
    float ridge = r2 * r2 * sqrt(rBase);
    return ridge;
}

// GGX microfacet specular for crisp sun glitter across ocean wavelets
float EvalGgxSpec(vec3 N, vec3 V, vec3 L, float rough) {
    vec3 H = normalize(V + L);
    float NdotH = max(dot(N, H), 0.0);
    float NdotV = max(dot(N, V), 1e-4);
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0) return 0.0;
    float a = rough * rough;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float D = a2 / max(kPi * d * d, 1e-6);
    float k = (rough + 1.0) * (rough + 1.0) * 0.125;
    float G = (NdotV / (NdotV * (1.0 - k) + k)) * (NdotL / (NdotL * (1.0 - k) + k));
    return (D * G) / max(4.0 * NdotV * NdotL, 1e-4) * NdotL;
}

void main() {
    uint debugMode = uint(uCam.reserved[0].x + 0.5);

    vec3 camPos = uCam.cameraPosAndTime.xyz;
    vec3 toCam = camPos - inWorldPos;
    float viewDist = length(toCam);
    vec3 V = toCam / max(viewDist, 1e-5);
    vec3 sunDir = normalize(uCam.lightDirAndAmbient.xyz);

    float timeSec = uOcean.params0.x;
    float turbidity = clamp(uOcean.params1.y, 0.25, 4.0);
    float L1 = max(uOcean.params2.x, 4.0);
    float L2 = max(uOcean.params2.y, 2.0);

    // 1. Dual-scale FFT normal + Jacobian whitecap foam + capillary micro-ripples
    vec2 uv1 = inBaseXZ / L1;
    vec2 uv2 = Rotate37(inBaseXZ) / L2 + vec2(0.37, 0.19);
    vec4 nf1 = texture(sampler2D(tNormalFoam, sWrapLinear), uv1);
    vec4 nf2 = texture(sampler2D(tNormalFoam, sWrapLinear), uv2);

    vec3 n1 = normalize(nf1.xyz);
    vec3 n2 = normalize(nf2.xyz);
    // Detail blending in slope space so micro-ripples ride cleanly over macro swells
    float detailFade = exp(-viewDist * 0.014);
    vec2 slope = (n1.xz / max(n1.y, 0.15)) * 1.55 +
                 (n2.xz / max(n2.y, 0.15)) * (0.82 * detailFade);

    // Fine capillary wave perturbation (skip on distant horizon where detailFade vanishes)
    if (detailFade > 0.06) {
        vec2 capUv = inBaseXZ * 2.8 + vec2(timeSec * 0.9, -timeSec * 0.6);
        float capA = ValueNoise(capUv) - 0.5;
        float capB = ValueNoise(Rotate37(capUv * 1.7) - vec2(timeSec * 0.7, timeSec * 1.1)) - 0.5;
        slope += vec2(capA, capB) * (0.16 * detailFade);
    }

    // M27 / E14: Sample rolling-center 256x256 shallow-water wake normal gradient & trailing foam
    float wakeHeight = 0.0;
    float wakeFoam = 0.0;
    float wakeMask = 0.0;
    bool inWakeBox = false;
    vec2 wakeUv = vec2(-1.0);
    if (uOcean.wakeParams.w > 0.5) {
        float wakeSize = max(uOcean.wakeParams.z, 8.0);
        wakeUv = (inBaseXZ - uOcean.wakeParams.xy) / wakeSize + vec2(0.5);
        if (wakeUv.x > 0.005 && wakeUv.x < 0.995 && wakeUv.y > 0.005 && wakeUv.y < 0.995) {
            inWakeBox = true;
            vec2 edge = smoothstep(vec2(0.01), vec2(0.11), wakeUv) *
                        smoothstep(vec2(0.01), vec2(0.11), vec2(1.0) - wakeUv);
            wakeMask = edge.x * edge.y;
            const float kWakeTx = 1.0 / 256.0;
            vec3 wc = textureLod(sampler2D(tWaterWake, sClampLinear), wakeUv, 0.0).rgb;
            float wR = textureLod(sampler2D(tWaterWake, sClampLinear), wakeUv + vec2(kWakeTx, 0.0), 0.0).r;
            float wU = textureLod(sampler2D(tWaterWake, sClampLinear), wakeUv + vec2(0.0, kWakeTx), 0.0).r;
            wakeHeight = wc.r * wakeMask;
            wakeFoam = clamp(wc.b * wakeMask, 0.0, 1.0);
            slope += vec2(-(wR - wc.r), -(wU - wc.r)) * (wakeMask * 5.5);
        }
    }

    // Distance normal flattening to eliminate specular horizon shimmering
    float horizonFlatten = exp(-viewDist * 0.0045);
    vec3 N = normalize(vec3(slope.x * horizonFlatten, 1.0, slope.y * horizonFlatten));
    if (dot(N, V) < 0.0) {
        N = normalize(N - V * (dot(N, V) - 0.02));
    }

    float jacobianFoam = clamp(nf1.w * 0.78 + nf2.w * 0.42, 0.0, 1.0);

    // 2. Screen UV & Underwater Depth Reconstruction
    vec2 screenUv = gl_FragCoord.xy * uCam.invViewportAndFlags.xy;
    float rawSceneDepth = textureLod(sampler2D(tSceneDepth, sClampLinear), screenUv, 0.0).r;
    bool hasSubmergedGeo = (rawSceneDepth < 0.9995);
    vec3 underwaterWorld = hasSubmergedGeo ? ReconstructWorldPos(screenUv, rawSceneDepth)
                                           : vec3(inWorldPos.x, inWorldPos.y - 30.0, inWorldPos.z);
    float waterDepth = hasSubmergedGeo ? max(0.0, inWorldPos.y - underwaterWorld.y) : 30.0;

    // 3. 20th Debug View: WATER diagnostic visualization (wave elevation + Jacobian foam + depth)
    if (debugMode == 19u) {
        float hVis = clamp(inWaveHeight * 1.2 + 0.5, 0.0, 1.0);
        vec3 deepCol = vec3(0.04, 0.14, 0.42);
        vec3 midCol = vec3(0.05, 0.58, 0.76);
        vec3 crestCol = vec3(0.88, 0.96, 1.00);
        vec3 vis = (hVis < 0.5) ? mix(deepCol, midCol, hVis * 2.0)
                                : mix(midCol, crestCol, (hVis - 0.5) * 2.0);
        // Highlight Jacobian folding foam in vivid orange-red
        vis = mix(vis, vec3(1.0, 0.35, 0.12), jacobianFoam * 0.85);
        // Highlight shoreline contact band in bright emerald
        float shoreBand = hasSubmergedGeo ? (1.0 - smoothstep(0.0, 0.85, waterDepth)) : 0.0;
        vis = mix(vis, vec3(0.18, 1.0, 0.65), shoreBand * 0.8);
        outHdrColor = vec4(clamp(vis, 0.0, 1.0), 1.0);
        return;
    }

    // 3B. 23rd Debug View (M27 / E14): WAKE interactive wave-field & rolling window visualization
    if (debugMode == 22u) {
        vec3 baseWater = vec3(0.03, 0.07, 0.15);
        if (inWakeBox) {
            float posCrest = clamp(wakeHeight * 3.8, 0.0, 1.0);
            float negTrough = clamp(-wakeHeight * 3.8, 0.0, 1.0);
            baseWater = vec3(0.05, 0.14, 0.24);
            baseWater += vec3(0.10, 0.88, 1.00) * posCrest;
            baseWater += vec3(1.00, 0.42, 0.14) * negTrough;
            baseWater = mix(baseWater, vec3(1.0, 0.98, 0.94), wakeFoam * 0.92);
            // Crisp cyan frame around rolling 64m simulation window
            float borderDist = min(min(wakeUv.x, 1.0 - wakeUv.x), min(wakeUv.y, 1.0 - wakeUv.y));
            float borderLine = 1.0 - smoothstep(0.004, 0.012, borderDist);
            baseWater = mix(baseWater, vec3(0.20, 0.95, 0.90), borderLine * 0.65);
        }
        outHdrColor = vec4(clamp(baseWater, 0.0, 1.0), 1.0);
        return;
    }

    if (debugMode != 0u && debugMode != 8u && debugMode != 18u) {
        if (debugMode == 2u) {
            outHdrColor = vec4(N * 0.5 + vec3(0.5), 1.0);
        } else {
            outHdrColor = vec4(0.04, 0.10, 0.18, 1.0);
        }
        return;
    }

    float dayFactor = clamp(uOcean.sunColorAndDay.w, 0.0, 1.0);
    vec3 physSunCol = uOcean.sunColorAndDay.rgb;

    // 4. Screen-Space Refraction + Underwater Caustics + Beer-Lambert Spectral Absorption
    // Skip refraction depth/color fetches in open deep ocean where no submerged geometry exists!
    vec3 deepScatter = mix(vec3(0.004, 0.012, 0.026), vec3(0.008, 0.042, 0.072), dayFactor);
    vec3 underwaterCol = deepScatter;
    if (hasSubmergedGeo) {
        float refractStrength = clamp(waterDepth * 0.025, 0.0, 0.045) * detailFade;
        vec2 refrUv = clamp(screenUv + N.xz * refractStrength, vec2(0.002), vec2(0.998));
        float refrDepth = textureLod(sampler2D(tSceneDepth, sClampLinear), refrUv, 0.0).r;
        if (refrDepth < gl_FragCoord.z) {
            refrUv = screenUv;
        }
        vec3 refrColor = textureLod(sampler2D(tOpaqueColor, sClampLinear), refrUv, 0.0).rgb;

        if (waterDepth < 10.0) {
            float caustics = EvalCaustics(underwaterWorld.xz, timeSec);
            float causticsAtten = exp(-waterDepth * 0.28) * smoothstep(0.0, 0.15, waterDepth) *
                                  (0.25 + 0.75 * dayFactor);
            refrColor += physSunCol * caustics * causticsAtten * 1.45;
        }

        vec3 sigmaA = vec3(0.42, 0.13, 0.055) * turbidity;
        vec3 transmittance = exp(-waterDepth * sigmaA);
        vec3 shallowTint = mix(vec3(0.012, 0.045, 0.055), vec3(0.025, 0.18, 0.21), dayFactor);
        vec3 waterBody = mix(deepScatter, shallowTint, exp(-waterDepth * 0.35));
        underwaterCol = mix(waterBody, refrColor, transmittance);
    }

    // 5. Subsurface Wave-Crest Scattering (translucent turquoise glow when sunlight backlights crests)
    float bsBase = clamp(dot(V, -sunDir + N * 0.45), 0.0, 1.0);
    float backScatter = bsBase * bsBase * bsBase;
    float crestHeight = clamp(inWaveHeight * 1.8 + 0.25, 0.0, 1.0);
    vec3 sssCol = vec3(0.02, 0.28, 0.26) * physSunCol * (0.25 + 0.75 * dayFactor) *
                  (backScatter * 0.85 + 0.18) * crestHeight * (1.0 - 0.5 * N.y);
    underwaterCol += sssCol;

    // Physical Water Schlick Fresnel (IOR = 1.333 -> F0 = 0.02), computed before SSR for gating
    float NdotV = clamp(dot(N, V), 0.0, 1.0);
    float omv = 1.0 - NdotV;
    float omv2 = omv * omv;
    float fresnel = 0.02 + 0.98 * (omv2 * omv2 * sqrt(omv));

    // 6. Physical Reflection: SkyView LUT + Volumetric Clouds + Pre-Projected Clip-Space SSR
    vec3 R = reflect(-V, N);
    if (R.y < 0.01) R = normalize(vec3(R.x, 0.01, R.z));
    vec3 envRefl = SampleSkyReflection(R, sunDir);

    // Composite mirrored volumetric cloud glow into ocean reflection when clouds are active
    if (uOcean.params2.w > 0.01) {
        vec2 reflCloudUv = clamp(vec2(screenUv.x + N.x * 0.08, 1.0 - screenUv.y + N.z * 0.06),
                                 vec2(0.01), vec2(0.99));
        vec4 cSample = textureLod(sampler2D(tVolClouds, sClampLinear), reflCloudUv, 0.0);
        envRefl = envRefl * mix(1.0, clamp(cSample.a, 0.0, 1.0), uOcean.params2.w * 0.75) +
                  cSample.rgb * (uOcean.params2.w * 0.75);
    }

    // 6-step Screen-Space Reflection using pre-projected clip-space ray (1.48x stride covers ~30m!)
    vec3 ssrColor = envRefl;
    float ssrConfidence = 0.0;
    if (viewDist < 68.0 && R.y < 0.45 && fresnel > 0.035) {
        vec4 clipPos = uCam.viewProj * vec4(inWorldPos + N * 0.08, 1.0);
        vec4 clipStep = uCam.viewProj * vec4(R * 1.05, 0.0);
        for (int s = 0; s < 6; ++s) {
            clipPos += clipStep;
            clipStep *= 1.48;
            if (clipPos.w <= 1e-4) break;
            vec3 ndcP = clipPos.xyz / clipPos.w;
            vec2 hitUv = vec2(ndcP.x * 0.5 + 0.5, 0.5 - ndcP.y * 0.5);
            if (hitUv.x < 0.01 || hitUv.x > 0.99 || hitUv.y < 0.01 || hitUv.y > 0.99) break;
            if (ndcP.z <= 0.0 || ndcP.z >= 0.9995) break;
            float hitZ = textureLod(sampler2D(tSceneDepth, sClampLinear), hitUv, 0.0).r;
            if (hitZ < 0.9995 && ndcP.z > hitZ && (ndcP.z - hitZ) < 0.035) {
                vec2 edge = smoothstep(vec2(0.01), vec2(0.10), hitUv) *
                            smoothstep(vec2(0.01), vec2(0.10), vec2(1.0) - hitUv);
                ssrColor = textureLod(sampler2D(tOpaqueColor, sClampLinear), hitUv, 0.0).rgb;
                ssrConfidence = edge.x * edge.y * 0.88;
                break;
            }
        }
    }
    vec3 reflColor = mix(envRefl, ssrColor, ssrConfidence);

    vec3 color = mix(underwaterCol, reflColor, clamp(fresnel, 0.02, 0.84));

    // 7. Crisp GGX Sun/Moon Glitter Path across Wavelets
    vec3 glitDir = (sunDir.y > -0.02) ? sunDir : normalize(vec3(-sunDir.x, max(-sunDir.y, 0.16), -sunDir.z));
    vec3 glitCol = (sunDir.y > -0.02) ? (physSunCol * (3.2 + 2.8 * dayFactor))
                                      : vec3(0.45, 0.58, 0.82);
    float rough = clamp(0.032 + viewDist * 0.00045, 0.032, 0.13);
    float spec = EvalGgxSpec(N, V, glitDir, rough);
    color += glitCol * spec * 2.25;

    // 8. Jacobian Whitecap Foam + Shoreline Contact Foam + Kelvin Wake Trail Foam
    bool nearShore = hasSubmergedGeo && (waterDepth < 0.90);
    if (jacobianFoam > 0.14 || nearShore || wakeFoam > 0.03) {
        float foamTex = ValueNoise(inBaseXZ * 3.8 + vec2(timeSec * 0.45, -timeSec * 0.35)) * 0.65 +
                        ValueNoise(inBaseXZ * 9.5 - vec2(timeSec * 0.7, timeSec * 0.5)) * 0.35;
        float crestMask = smoothstep(0.22, 0.66, jacobianFoam * (0.72 + 0.68 * foamTex));
        float shoreMask = 0.0;
        if (nearShore) {
            float waveLap = 0.5 + 0.5 * sin(waterDepth * 14.0 - timeSec * 4.2 + foamTex * 4.0);
            shoreMask = (1.0 - smoothstep(0.05, 0.85, waterDepth)) *
                        smoothstep(0.20, 0.75, foamTex * 0.75 + waveLap * 0.45);
        }
        float wakeMaskFoam = smoothstep(0.04, 0.62, wakeFoam * (0.75 + 0.55 * foamTex));
        float totalFoam = clamp(max(max(crestMask * 0.86, shoreMask * 0.94), wakeMaskFoam * 0.92),
                                0.0, 1.0);
        vec3 foamAlbedo = mix(vec3(0.18, 0.22, 0.30), vec3(0.92, 0.94, 0.96), dayFactor) *
                          mix(vec3(0.65, 0.75, 0.90), physSunCol, 0.65);
        color = mix(color, foamAlbedo, totalFoam);
    }

    // 9. Atmospheric Aerial Perspective Horizon Blend
    vec3 horizonDir = normalize(vec3(-V.x, 0.025, -V.z));
    vec3 horizonColor = SampleSkyReflection(horizonDir, sunDir);
    float aerialFog = clamp(1.0 - exp(-viewDist * 0.0028), 0.0, 0.80);
    color = mix(color, horizonColor, aerialFog);

    outHdrColor = vec4(max(color, vec3(0.0)), 1.0);
}
