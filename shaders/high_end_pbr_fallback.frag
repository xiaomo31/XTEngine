#version 450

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

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inColor;
layout(location = 4) flat in uint inMaterialId;
layout(location = 5) in vec4 inTangent;

layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;

void main() {
    vec3 alb = texture(sampler2D(tFallbackAlbedo, sLinear), inUv).rgb * inColor.rgb;
    vec2 screenUv = gl_FragCoord.xy * uCam.invViewportAndFlags.xy;
    vec2 shadowAo = texture(sampler2D(tShadowAo, sLinear), screenUv).rg;
    float sunVis = (uCam.invViewportAndFlags.w > 0.5) ? shadowAo.r : 1.0;
    float ao = (uCam.invViewportAndFlags.w > 0.5) ? shadowAo.g : 1.0;

    vec3 N = normalize(inNormal);
    vec3 V = normalize(uCam.cameraPosAndTime.xyz - inWorldPos);
    vec3 L = normalize(uCam.lightDirAndAmbient.xyz);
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
