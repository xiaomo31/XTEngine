#version 450

layout(set = 0, binding = 0) uniform texture2D tHdrScene;
layout(set = 0, binding = 1) uniform sampler sLinear;
layout(set = 0, binding = 2) uniform texture2D tBloom;
layout(std430, set = 0, binding = 3) readonly buffer ExposureBuf {
    vec4 state;  // x = adaptedExposure (1.0 when disabled), y = avgLum, z = targetExp, w = init
} uExposure;

layout(push_constant) uniform PostPC {
    float exposure;
    float vignette;
    float gammaInv;
    float bloomIntensity;
} pc;

layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;

void main() {
    vec3 sceneHdr = texture(sampler2D(tHdrScene, sLinear), inUv).rgb;
    // Diagnostic passthrough mode (pc.exposure < 0.0): bypass Bloom, AutoExposure, ACES & vignette
    if (pc.exposure < 0.0) {
        vec3 dbg = clamp(sceneHdr, 0.0, 1.0);
        if (pc.gammaInv > 0.0) {
            dbg = pow(dbg, vec3(pc.gammaInv));
        }
        outColor = vec4(dbg, 1.0);
        return;
    }
    if (pc.bloomIntensity > 0.0) {
        vec3 bloomHdr = texture(sampler2D(tBloom, sLinear), inUv).rgb;
        sceneHdr += bloomHdr * pc.bloomIntensity;
    }
    float effectiveExposure = pc.exposure * max(uExposure.state.x, 1e-4);
    vec3 hdr = sceneHdr * effectiveExposure;
    // ACES Filmic tone mapping curve (Narkowicz 2015)
    vec3 a = hdr * (2.51 * hdr + 0.03);
    vec3 b = hdr * (2.43 * hdr + 0.59) + 0.14;
    vec3 mapped = clamp(a / b, 0.0, 1.0);
    vec2 d = inUv - vec2(0.5);
    float vig = 1.0 - pc.vignette * dot(d, d);
    mapped = pow(max(mapped * vig, vec3(0.0)), vec3(pc.gammaInv));
    outColor = vec4(mapped, 1.0);
}
