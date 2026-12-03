#version 460
#extension GL_EXT_nonuniform_qualifier : require

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 viewProj;
    vec4 cameraPosAndTime;
    vec4 lightDirAndAmbient;
    mat4 invViewProj;
    vec4 invViewportAndFlags;
    uvec4 bindlessSlots;        // [iblIrradianceSlot, linearSamplerSlot, matBufSlot, matCount]
    mat4 prevViewProj;
    vec4 hizParams;
    vec4 jitterAndPrevJitter;
    uvec4 extraSlots;           // [iblPrefilterSlot, iblBrdfLutSlot, pointLightBufSlot, pointLightCount]
    vec4 lightingParams;        // [iblEnabled, normalMapEnabled, softShadowConeRad, iblIntensity]
    vec4 reserved[4];
} uCam;

layout(set = 1, binding = 0) uniform texture2D tShadowAo;
layout(set = 1, binding = 1) uniform texture2D tFallbackAlbedo;
layout(set = 1, binding = 2) uniform sampler sLinear;

struct PbrMaterialGpu {
    uvec4 slotInfo;             // [albedoSlot, mrSlot, samplerSlot, normalSlot]
    uvec4 extraSlots;           // [occlusionSlot, emissiveSlot, flags, alphaMode]
    vec4 baseTint;              // rgba = baseColorFactor
    vec4 pbrParams;             // [roughnessScale, metallicScale, legacyEmissiveScale, instTintMix]
    vec4 emissiveAndScales;     // rgb = emissiveFactor * emissiveStrength, w = normalScale
    vec4 occlusionAndAlpha;     // x = occlusionStrength, y = alphaCutoff, z = reserved, w = reserved
};

struct PointLightGpu {
    vec4 posAndRadius;       // xyz = world pos, w = range radius
    vec4 colorAndIntensity;  // rgb = linear color, w = intensity
};

layout(set = 2, binding = 0) uniform texture2D uBindlessTex[];
layout(set = 2, binding = 2) uniform sampler uBindlessSamplers[];
layout(std430, set = 2, binding = 3) readonly buffer MaterialTableBuf {
    PbrMaterialGpu materials[];
} uBindlessMatBuf[];
layout(std430, set = 2, binding = 3) readonly buffer PointLightTableBuf {
    PointLightGpu lights[];
} uBindlessLightBuf[];

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inColor;
layout(location = 4) flat in uint inMaterialId;
layout(location = 5) in vec4 inTangent;

layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;
const uint kMatFlagLegacyMrEmissive = 1u;
const uint kMatFlagDoubleSided = 2u;
const uint kMatFlagUnlit = 4u;

float DistributionGGX(vec3 N, vec3 H, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
    float denom = (NdotH2 * (a2 - 1.0) + 1.0);
    return a2 / max(kPi * denom * denom, 1e-5);
}

float GeometrySchlickGGX(float NdotV, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / max(NdotV * (1.0 - k) + k, 1e-5);
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness) {
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    return GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
}

vec3 FresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

vec3 FresnelSchlickRoughness(float cosTheta, vec3 F0, float roughness) {
    return F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

vec2 DirToEquirectUv(vec3 d) {
    float phi = atan(d.z, d.x);
    float theta = acos(clamp(d.y, -1.0, 1.0));
    return vec2(phi / (2.0 * kPi) + 0.5, theta / kPi);
}

vec3 EvaluateGGXLight(vec3 N, vec3 V, vec3 L, vec3 radiance, vec3 baseColor, float roughness,
                      float metallic, vec3 F0) {
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0) return vec3(0.0);
    float NdotV = max(dot(N, V), 0.001);
    vec3 H = normalize(V + L);
    float NDF = DistributionGGX(N, H, roughness);
    float G = GeometrySmith(N, V, L, roughness);
    vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);
    vec3 spec = (NDF * G * F) / max(4.0 * NdotV * NdotL, 0.001);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);
    return (kD * baseColor / kPi + spec) * radiance * NdotL;
}

vec3 HashClusterColor(uint id) {
    uint h = id * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    float hue = float(h & 0xFFFu) / 4096.0;
    vec3 k = vec3(1.0, 2.0 / 3.0, 1.0 / 3.0);
    vec3 p = abs(fract(vec3(hue) + k) * 6.0 - 3.0);
    return mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), 0.78) * 0.92;
}

float ComputeLinearDepthVis(float fragDepth, float nearP, float farP) {
    float linD = (nearP * farP) / max(farP - fragDepth * (farP - nearP), 1e-5);
    return 1.0 - clamp(log2(1.0 + max(linD - nearP, 0.0)) / log2(1.0 + max(farP - nearP, 1.0)),
                       0.0, 1.0);
}

void main() {
    uint matBufSlot = uCam.bindlessSlots.z;
    uint matCount = max(1u, uCam.bindlessSlots.w);
    uint matIdx = min(inMaterialId & 0xFFFFu, matCount - 1u);
    uint clusterId = inMaterialId >> 16u;
    uint debugMode = uint(uCam.reserved[0].x + 0.5);

    PbrMaterialGpu mat = uBindlessMatBuf[nonuniformEXT(matBufSlot)].materials[matIdx];
    uint albSlot = mat.slotInfo.x;
    uint mrSlot = mat.slotInfo.y;
    uint sampSlot = mat.slotInfo.z;
    uint normalSlot = mat.slotInfo.w;
    uint occSlot = mat.extraSlots.x;
    uint emissiveSlot = mat.extraSlots.y;
    uint matFlags = mat.extraSlots.z;
    uint alphaMode = mat.extraSlots.w;

    vec4 albSample = texture(
        sampler2D(uBindlessTex[nonuniformEXT(albSlot)],
                  uBindlessSamplers[nonuniformEXT(sampSlot)]),
        inUv);

    float alpha = clamp(albSample.a * mat.baseTint.a, 0.0, 1.0);
    if (alphaMode == 1u && alpha < mat.occlusionAndAlpha.y) {
        discard;
    }
    float outAlpha = (alphaMode == 2u) ? alpha : 1.0;

    vec3 baseColor = albSample.rgb * mat.baseTint.rgb;
    baseColor = mix(baseColor, baseColor * inColor.rgb, clamp(mat.pbrParams.w, 0.0, 1.0));

    // KHR_materials_unlit: direct albedo output without lighting (in Final or Albedo mode)
    if ((matFlags & kMatFlagUnlit) != 0u && (debugMode == 0u || debugMode == 3u)) {
        outHdrColor = vec4(baseColor, outAlpha);
        return;
    }

    vec4 mrSample = texture(
        sampler2D(uBindlessTex[nonuniformEXT(mrSlot)],
                  uBindlessSamplers[nonuniformEXT(sampSlot)]),
        inUv);

    float roughness = clamp(mrSample.g * mat.pbrParams.x, 0.08, 1.0);
    float metallic = clamp(mrSample.b * mat.pbrParams.y, 0.0, 1.0);

    vec2 screenUv = gl_FragCoord.xy * uCam.invViewportAndFlags.xy;
    vec2 shadowAo = texture(sampler2D(tShadowAo, sLinear), screenUv).rg;
    float sunVis = (uCam.invViewportAndFlags.w > 0.5) ? shadowAo.r : 1.0;
    float ao = (uCam.invViewportAndFlags.w > 0.5) ? shadowAo.g : 1.0;

    // glTF 2.0 occlusionTexture (R channel) modulated by occlusionStrength
    if (occSlot != 0u) {
        float occR = texture(
            sampler2D(uBindlessTex[nonuniformEXT(occSlot)],
                      uBindlessSamplers[nonuniformEXT(sampSlot)]),
            inUv).r;
        float occFactor = mix(1.0, occR, clamp(mat.occlusionAndAlpha.x, 0.0, 1.0));
        ao *= occFactor;
    }

    vec3 N = normalize(inNormal);
    // Tangent-space normal mapping (TBN perturbation) with glTF normalTexture.scale
    if (uCam.lightingParams.y > 0.5 && normalSlot != 0u) {
        vec3 mapN = texture(
            sampler2D(uBindlessTex[nonuniformEXT(normalSlot)],
                      uBindlessSamplers[nonuniformEXT(sampSlot)]),
            inUv).xyz * 2.0 - vec3(1.0);
        mapN.xy *= mat.emissiveAndScales.w;
        vec3 T = inTangent.xyz - N * dot(N, inTangent.xyz);
        float tLen = length(T);
        if (tLen > 1e-5) {
            T /= tLen;
            vec3 B = cross(N, T) * ((inTangent.w < 0.0) ? -1.0 : 1.0);
            N = normalize(T * mapN.x + B * mapN.y + N * mapN.z);
        }
    }
    // glTF 2.0 doubleSided: negate perturbed shading normal on back-facing fragments
    if ((matFlags & kMatFlagDoubleSided) != 0u && !gl_FrontFacing) {
        N = -N;
    }

    if (debugMode != 0u) {
        vec3 Ldbg = normalize(uCam.lightDirAndAmbient.xyz);
        if (debugMode == 1u) {
            float dVis = ComputeLinearDepthVis(gl_FragCoord.z, max(uCam.reserved[0].y, 1e-3),
                                               max(uCam.reserved[0].z, 1.0));
            outHdrColor = vec4(vec3(dVis), outAlpha);
            return;
        } else if (debugMode == 2u) {
            outHdrColor = vec4(N * 0.5 + vec3(0.5), outAlpha);
            return;
        } else if (debugMode == 3u) {
            outHdrColor = vec4(baseColor, outAlpha);
            return;
        } else if (debugMode == 4u) {
            outHdrColor = vec4(metallic, roughness, ao, outAlpha);
            return;
        } else if (debugMode == 5u) {
            outHdrColor = vec4(vec3(sunVis), outAlpha);
            return;
        } else if (debugMode == 6u) {
            outHdrColor = vec4(vec3(ao), outAlpha);
            return;
        } else if (debugMode == 7u) {
            float shade = 0.50 + 0.50 * max(dot(N, Ldbg), 0.0);
            outHdrColor = vec4(HashClusterColor(max(clusterId, 1u)) * shade, outAlpha);
            return;
        }
    }

    vec3 V = normalize(uCam.cameraPosAndTime.xyz - inWorldPos);
    vec3 L = normalize(uCam.lightDirAndAmbient.xyz);
    vec3 F0 = mix(vec3(0.04), baseColor, metallic);

    // 1. Directional sun GGX direct lighting
    vec3 sunRadiance = vec3(2.85, 2.75, 2.55);
    vec3 direct = EvaluateGGXLight(N, V, L, sunRadiance, baseColor, roughness, metallic, F0) * sunVis;

    // 2. Dynamic multi-point-light GGX direct lighting (up to 16 lights via Bindless SSBO)
    uint lightBufSlot = uCam.extraSlots.z;
    uint lightCount = min(uCam.extraSlots.w, 16u);
    if (lightBufSlot != 0u && lightCount > 0u) {
        for (uint li = 0u; li < lightCount; ++li) {
            PointLightGpu pl = uBindlessLightBuf[nonuniformEXT(lightBufSlot)].lights[li];
            vec3 toLight = pl.posAndRadius.xyz - inWorldPos;
            float distSq = dot(toLight, toLight);
            float radius = max(pl.posAndRadius.w, 0.01);
            if (distSq < radius * radius) {
                float dist = sqrt(max(distSq, 1e-4));
                vec3 pL = toLight / dist;
                float ratio = dist / radius;
                float r2 = ratio * ratio;
                float smoothWin = clamp(1.0 - r2 * r2, 0.0, 1.0);
                float atten = (smoothWin * smoothWin) / (distSq + 0.25);
                vec3 pRad = pl.colorAndIntensity.rgb * pl.colorAndIntensity.w * atten;
                direct += EvaluateGGXLight(N, V, pL, pRad, baseColor, roughness, metallic, F0);
            }
        }
    }

    // 3. Ambient / Split-Sum Compute IBL
    vec3 ambient = vec3(0.0);
    vec3 envSpec = vec3(0.0);
    vec3 R = reflect(-V, N);
    float NdotV = max(dot(N, V), 0.001);

    if (uCam.lightingParams.x > 0.5 && uCam.bindlessSlots.x != 0u &&
        uCam.extraSlots.x != 0u && uCam.extraSlots.y != 0u) {
        uint irrSlot = uCam.bindlessSlots.x;
        uint preSlot = uCam.extraSlots.x;
        uint brdfSlot = uCam.extraSlots.y;
        float iblGain = max(uCam.lightingParams.w, 0.1);

        vec3 F_ibl = FresnelSchlickRoughness(NdotV, F0, roughness);
        vec3 kD_ibl = (vec3(1.0) - F_ibl) * (1.0 - metallic);
        vec3 irradiance = texture(
            sampler2D(uBindlessTex[nonuniformEXT(irrSlot)], sLinear),
            DirToEquirectUv(N)).rgb;
        ambient = kD_ibl * baseColor * irradiance * iblGain * ao;

        float mipLevel = roughness * 4.0;
        vec3 prefiltered = textureLod(
            sampler2D(uBindlessTex[nonuniformEXT(preSlot)], sLinear),
            DirToEquirectUv(R), mipLevel).rgb;
        vec2 brdf = texture(
            sampler2D(uBindlessTex[nonuniformEXT(brdfSlot)], sLinear),
            vec2(clamp(NdotV, 0.01, 0.99), clamp(roughness, 0.02, 0.99))).rg;
        envSpec = prefiltered * (F_ibl * brdf.x + vec3(brdf.y)) * iblGain * ao;
    } else {
        vec3 H = normalize(V + L);
        vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);
        vec3 skyColor = vec3(0.32, 0.44, 0.65);
        vec3 groundColor = vec3(0.14, 0.12, 0.10);
        vec3 hemi = mix(groundColor, skyColor, N.y * 0.5 + 0.5);
        ambient = baseColor * hemi * (uCam.lightDirAndAmbient.w * 1.65) * ao;
        envSpec = mix(groundColor, skyColor * 1.4, R.y * 0.5 + 0.5) * F * (1.0 - roughness * 0.7) * ao;
    }

    // 4. Emissive (glTF 2.0 emissiveTexture * emissiveFactor * strength, or legacy procedural mr.r mask)
    vec3 emissive = vec3(0.0);
    if ((matFlags & kMatFlagLegacyMrEmissive) != 0u) {
        emissive = baseColor * (mrSample.r * mat.pbrParams.z) * 1.8;
    } else if (emissiveSlot != 0u) {
        vec3 emSample = texture(
            sampler2D(uBindlessTex[nonuniformEXT(emissiveSlot)],
                      uBindlessSamplers[nonuniformEXT(sampSlot)]),
            inUv).rgb;
        emissive = emSample * mat.emissiveAndScales.rgb;
    } else {
        emissive = mat.emissiveAndScales.rgb;
    }

    outHdrColor = vec4(direct + ambient + envSpec + emissive, outAlpha);
}
