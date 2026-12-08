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

layout(set = 0, binding = 1) uniform ParticleFrameUBO {
    vec4 simParams;
    vec4 cameraPosTime;
    vec4 cameraRight; // xyz = right, w = debugHeatmap
    vec4 cameraUp;    // xyz = up, w = maxParticles
    uvec4 counts;
} uFrame;

layout(set = 0, binding = 4) uniform texture2D tSceneDepth;
layout(set = 0, binding = 5) uniform sampler sClampNearest;

layout(location = 0) in vec2 inQuadUv;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec3 inWorldPos;
layout(location = 3) in vec4 inParams; // x = softFade, y = isAdditive, z = isStreak, w = ageNorm

layout(location = 0) out vec4 outHdrColor;

vec3 ReconstructWorldPos(vec2 uv, float depthZ) {
    vec4 ndc = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depthZ, 1.0);
    vec4 wh = uCam.invViewProj * ndc;
    return wh.xyz / max(abs(wh.w), 1e-6) * (wh.w < 0.0 ? -1.0 : 1.0);
}

void main() {
    // 1. Procedural soft sprite / velocity-stretched rain streak mask
    float mask = 0.0;
    if (inParams.z > 0.5) {
        // Velocity-stretched rain / splash streak
        float wx = clamp(1.0 - abs(inQuadUv.x), 0.0, 1.0);
        float wy = clamp(1.0 - abs(inQuadUv.y), 0.0, 1.0);
        mask = pow(wx, 1.35) * pow(wy, 0.75);
    } else {
        float r2 = dot(inQuadUv, inQuadUv);
        if (r2 >= 1.0) discard;
        mask = pow(1.0 - r2, 1.65);
    }
    if (mask < 0.004) discard;

    // 2. Exact depth test + physical world-distance Depth Soft Particles against opaque + FFT ocean
    vec2 uv = gl_FragCoord.xy * uCam.invViewportAndFlags.xy;
    float sceneDepth = textureLod(sampler2D(tSceneDepth, sClampNearest), uv, 0.0).r;
    if (gl_FragCoord.z >= sceneDepth) discard;

    float softFade = 1.0;
    if (inParams.x > 0.001 && sceneDepth < 0.99995) {
        vec3 sceneWorld = ReconstructWorldPos(uv, sceneDepth);
        float sceneDist = length(sceneWorld - uCam.cameraPosAndTime.xyz);
        float partDist = length(inWorldPos - uCam.cameraPosAndTime.xyz);
        float depthDiff = max(0.0, sceneDist - partDist);
        softFade = clamp(depthDiff / inParams.x, 0.0, 1.0);
        softFade = softFade * softFade * (3.0 - 2.0 * softFade);
    }

    float finalAlpha = clamp(inColor.a * mask * softFade, 0.0, 1.0);
    if (finalAlpha < 0.002) discard;

    // 3. PARTICLES diagnostic view (#21): show Additive (gold) vs Alpha (cyan) overdraw clearly
    if (uFrame.cameraRight.w > 0.5) {
        vec3 dbgColor = (inParams.y > 0.5) ? vec3(1.0, 0.65, 0.15) : vec3(0.18, 0.92, 0.98);
        outHdrColor = vec4(dbgColor * (0.45 + 0.55 * (1.0 - inParams.w)), finalAlpha * 0.85);
        return;
    }

    vec3 rgb = inColor.rgb;
    if (inParams.y < 0.5) {
        // Alpha particles (spray/foam/rain) respond to sun height & sunset warmth naturally
        vec3 sunDir = normalize(uCam.lightDirAndAmbient.xyz);
        float sunUp = clamp(sunDir.y * 2.5 + 0.35, 0.18, 1.0);
        float sunsetWarm = clamp(1.0 - abs(sunDir.y - 0.14) * 3.8, 0.0, 1.0);
        vec3 lightTint = mix(vec3(0.45, 0.56, 0.72), vec3(1.05, 0.98, 0.92), sunUp);
        lightTint = mix(lightTint, vec3(1.25, 0.84, 0.56), sunsetWarm * 0.55);
        rgb *= lightTint;
    }

    outHdrColor = vec4(rgb, finalAlpha);
}
