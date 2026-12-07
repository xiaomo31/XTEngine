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

layout(set = 1, binding = 0) uniform texture2D tShadowAo;
layout(set = 1, binding = 1) uniform texture2D tFallbackAlbedo;
layout(set = 1, binding = 2) uniform sampler sLinear;

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inColor;
layout(location = 4) flat in uint inMaterialId;
layout(location = 5) in vec4 inTangent;

layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;

vec3 HashClusterColor(uint id) {
    uint h = id * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    float hue = float(h & 0xFFFu) / 4096.0;
    vec3 k = vec3(1.0, 2.0 / 3.0, 1.0 / 3.0);
    vec3 p = abs(fract(vec3(hue) + k) * 6.0 - 3.0);
    return mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), 0.78) * 0.92;
}

void main() {
    vec3 alb = texture(sampler2D(tFallbackAlbedo, sLinear), inUv).rgb * inColor.rgb;
    vec2 screenUv = gl_FragCoord.xy * uCam.invViewportAndFlags.xy;
    vec2 shadowAo = texture(sampler2D(tShadowAo, sLinear), screenUv).rg;
    float sunVis = (uCam.invViewportAndFlags.w > 0.5) ? shadowAo.r : 1.0;
    float ao = (uCam.invViewportAndFlags.w > 0.5) ? shadowAo.g : 1.0;

    vec3 N = normalize(inNormal);
    vec3 V = normalize(uCam.cameraPosAndTime.xyz - inWorldPos);
    vec3 L = normalize(uCam.lightDirAndAmbient.xyz);

    uint debugMode = uint(uCam.reserved[0].x + 0.5);
    if (debugMode != 0u) {
        if (debugMode == 1u) {
            float nearP = max(uCam.reserved[0].y, 1e-3);
            float farP = max(uCam.reserved[0].z, 1.0);
            float linD = (nearP * farP) / max(farP - gl_FragCoord.z * (farP - nearP), 1e-5);
            float dVis = 1.0 - clamp(log2(1.0 + max(linD - nearP, 0.0)) /
                                     log2(1.0 + max(farP - nearP, 1.0)), 0.0, 1.0);
            outHdrColor = vec4(vec3(dVis), 1.0);
            return;
        } else if (debugMode == 2u) {
            outHdrColor = vec4(N * 0.5 + vec3(0.5), 1.0);
            return;
        } else if (debugMode == 3u) {
            outHdrColor = vec4(alb, 1.0);
            return;
        } else if (debugMode == 4u) {
            outHdrColor = vec4(0.15, 0.55, ao, 1.0);
            return;
        } else if (debugMode == 5u) {
            outHdrColor = vec4(vec3(sunVis), 1.0);
            return;
        } else if (debugMode == 6u) {
            outHdrColor = vec4(vec3(ao), 1.0);
            return;
        } else if (debugMode == 7u) {
            uint clusterId = max((inMaterialId >> 16u) & 0x3FFFu, 1u);
            float shade = 0.50 + 0.50 * max(dot(N, L), 0.0);
            outHdrColor = vec4(HashClusterColor(clusterId) * shade, 1.0);
            return;
        } else if (debugMode == 16u) {
            uint lodLevel = (inMaterialId >> 30u) & 3u;
            float shade = 0.45 + 0.55 * max(dot(N, L), 0.0);
            vec3 lodCol = (lodLevel == 0u) ? vec3(0.14, 0.88, 0.34)
                          : ((lodLevel == 1u) ? vec3(0.96, 0.80, 0.14) : vec3(0.18, 0.54, 0.98));
            outHdrColor = vec4(lodCol * shade, 1.0);
            return;
        }
    }

    vec3 H = normalize(V + L);

    float NdotL = max(dot(N, L), 0.0);
    float spec = pow(max(dot(N, H), 0.0), 32.0) * 0.28;
    vec3 direct = (alb / kPi + vec3(spec)) * vec3(2.85, 2.75, 2.55) * NdotL * sunVis;

    vec3 skyColor = vec3(0.32, 0.44, 0.65);
    vec3 groundColor = vec3(0.14, 0.12, 0.10);
    vec3 hemi = mix(groundColor, skyColor, N.y * 0.5 + 0.5);
    vec3 ambient = alb * hemi * (uCam.lightDirAndAmbient.w * 1.65) * ao;
    outHdrColor = vec4(direct + ambient, 1.0);
}
