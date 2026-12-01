#version 460
#extension GL_EXT_nonuniform_qualifier : require

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 viewProj;
    vec4 cameraPosAndTime;
    vec4 lightDirAndAmbient;
    mat4 invViewProj;
    vec4 invViewportAndFlags;
    uvec4 bindlessSlots;
} uCam;

layout(set = 1, binding = 0) uniform texture2D tShadowAo;
layout(set = 1, binding = 1) uniform texture2D tFallbackAlbedo;
layout(set = 1, binding = 2) uniform sampler sLinear;

struct PbrMaterialGpu {
    uvec4 slotInfo;   // [albedoSlot, mrSlot, samplerSlot, matType]
    vec4 baseTint;
    vec4 pbrParams;   // [roughnessScale, metallicScale, emissiveStrength, instTintMix]
};

layout(set = 2, binding = 0) uniform texture2D uBindlessTex[];
layout(set = 2, binding = 2) uniform sampler uBindlessSamplers[];
layout(std430, set = 2, binding = 3) readonly buffer MaterialTableBuf {
    PbrMaterialGpu materials[];
} uBindlessMatBuf[];

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inColor;
layout(location = 4) flat in uint inMaterialId;

layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;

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

void main() {
    uint matBufSlot = uCam.bindlessSlots.z;
    uint matCount = max(1u, uCam.bindlessSlots.w);
    uint matIdx = min(inMaterialId, matCount - 1u);

    PbrMaterialGpu mat = uBindlessMatBuf[nonuniformEXT(matBufSlot)].materials[matIdx];
    uint albSlot = mat.slotInfo.x;
    uint mrSlot = mat.slotInfo.y;
    uint sampSlot = mat.slotInfo.z;

    vec4 albSample = texture(
        sampler2D(uBindlessTex[nonuniformEXT(albSlot)],
                  uBindlessSamplers[nonuniformEXT(sampSlot)]),
        inUv);
    vec4 mrSample = texture(
        sampler2D(uBindlessTex[nonuniformEXT(mrSlot)],
                  uBindlessSamplers[nonuniformEXT(sampSlot)]),
        inUv);

    vec3 baseColor = albSample.rgb * mat.baseTint.rgb;
    baseColor = mix(baseColor, baseColor * inColor.rgb, clamp(mat.pbrParams.w, 0.0, 1.0));
    float roughness = clamp(mrSample.g * mat.pbrParams.x, 0.08, 1.0);
    float metallic = clamp(mrSample.b * mat.pbrParams.y, 0.0, 1.0);
    float emissiveMask = mrSample.r * mat.pbrParams.z;

    vec2 screenUv = gl_FragCoord.xy * uCam.invViewportAndFlags.xy;
    vec2 shadowAo = texture(sampler2D(tShadowAo, sLinear), screenUv).rg;
    float sunVis = (uCam.invViewportAndFlags.w > 0.5) ? shadowAo.r : 1.0;
    float ao = (uCam.invViewportAndFlags.w > 0.5) ? shadowAo.g : 1.0;

    vec3 N = normalize(inNormal);
    vec3 V = normalize(uCam.cameraPosAndTime.xyz - inWorldPos);
    vec3 L = normalize(uCam.lightDirAndAmbient.xyz);
    vec3 H = normalize(V + L);

    float NdotL = max(dot(N, L), 0.0);
    float NdotV = max(dot(N, V), 0.001);

    vec3 F0 = mix(vec3(0.04), baseColor, metallic);
    float NDF = DistributionGGX(N, H, roughness);
    float G = GeometrySmith(N, V, L, roughness);
    vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);

    vec3 spec = (NDF * G * F) / max(4.0 * NdotV * NdotL, 0.001);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);
    vec3 sunRadiance = vec3(2.85, 2.75, 2.55);
    vec3 direct = (kD * baseColor / kPi + spec) * sunRadiance * NdotL * sunVis;

    vec3 skyColor = vec3(0.32, 0.44, 0.65);
    vec3 groundColor = vec3(0.14, 0.12, 0.10);
    vec3 hemi = mix(groundColor, skyColor, N.y * 0.5 + 0.5);
    vec3 ambient = baseColor * hemi * (uCam.lightDirAndAmbient.w * 1.65) * ao;
    // Metallic environment bounce approximation
    vec3 R = reflect(-V, N);
    vec3 envSpec = mix(groundColor, skyColor * 1.4, R.y * 0.5 + 0.5) * F * (1.0 - roughness * 0.7) * ao;

    vec3 emissive = baseColor * emissiveMask * 1.8;
    outHdrColor = vec4(direct + ambient + envSpec + emissive, 1.0);
}
