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

layout(set = 0, binding = 1) uniform texture2D tSkyEnv;
layout(set = 0, binding = 2) uniform sampler sSkyLinear;

layout(push_constant) uniform SkyboxPC {
    float exposure;
    float useEnvTex;
    float sunIntensity;
    float pad;
} pc;

layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outHdrColor;

const float kPi = 3.14159265359;

vec2 DirToEquirectUv(vec3 d) {
    float phi = atan(d.z, d.x);
    float theta = acos(clamp(d.y, -1.0, 1.0));
    return vec2(phi / (2.0 * kPi) + 0.5, theta / kPi);
}

vec3 EvalAnalyticalSky(vec3 dir, vec3 sunDir, float sunPower) {
    vec3 zenithColor = vec3(0.18, 0.42, 0.85);
    vec3 horizonColor = vec3(0.72, 0.82, 0.94);
    vec3 groundColor = vec3(0.16, 0.14, 0.12);

    float upFactor = clamp(dir.y, 0.0, 1.0);
    float downFactor = clamp(-dir.y, 0.0, 1.0);
    vec3 sky = mix(horizonColor, zenithColor, pow(upFactor, 0.55));
    vec3 env = (dir.y >= 0.0) ? sky : mix(horizonColor * 0.55, groundColor, pow(downFactor, 0.45));

    float sunCos = max(dot(dir, sunDir), 0.0);
    vec3 sunHalo = vec3(1.0, 0.86, 0.65) * pow(sunCos, 24.0) * 0.85;
    vec3 sunDisc = vec3(1.0, 0.95, 0.85) * smoothstep(0.9965, 0.9992, sunCos) * (sunPower * 3.5);
    return env + sunHalo + sunDisc;
}

void main() {
    uint debugMode = uint(uCam.reserved[0].x + 0.5);
    // debugMode == 8u (SSR) needs real skybox in HDR source so reflections see sky; SsrComposite handles isolated view
    if (debugMode != 0u && debugMode != 8u) {
        if (debugMode == 1u) {
            outHdrColor = vec4(0.0, 0.0, 0.0, 1.0);
        } else if (debugMode == 5u || debugMode == 6u) {
            outHdrColor = vec4(0.10, 0.12, 0.16, 1.0);
        } else {
            outHdrColor = vec4(0.05, 0.06, 0.08, 1.0);
        }
        return;
    }

    // 使用未抖动 invViewProj 从远平面 NDC 还原世界空间视线方向（Y-up NDC 对应 uv.y=0 顶部）
    vec4 ndc = vec4(inUv.x * 2.0 - 1.0, 1.0 - inUv.y * 2.0, 1.0, 1.0);
    vec4 worldH = uCam.invViewProj * ndc;
    vec3 worldPos = worldH.xyz / max(abs(worldH.w), 1e-6) * (worldH.w < 0.0 ? -1.0 : 1.0);
    vec3 dir = normalize(worldPos - uCam.cameraPosAndTime.xyz);

    vec3 skyColor;
    if (pc.useEnvTex > 0.5) {
        skyColor = texture(sampler2D(tSkyEnv, sSkyLinear), DirToEquirectUv(dir)).rgb;
    } else {
        vec3 sunDir = normalize(uCam.lightDirAndAmbient.xyz);
        skyColor = EvalAnalyticalSky(dir, sunDir, max(pc.sunIntensity, 1.0));
    }
    outHdrColor = vec4(max(skyColor * max(pc.exposure, 0.01), vec3(0.0)), 1.0);
}
