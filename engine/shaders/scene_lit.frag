#version 450

layout(set = 1, binding = 0) uniform texture2D tAlbedo;
layout(set = 1, binding = 1) uniform sampler sLinear;

layout(location = 0) in vec3 inNormal;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec3 inLightDir;
layout(location = 4) in float inAmbient;

layout(location = 0) out vec4 outHdrColor;

void main() {
    vec3 n = normalize(inNormal);
    vec3 l = normalize(inLightDir);
    float ndotl = max(dot(n, l), 0.0);
    vec4 texel = texture(sampler2D(tAlbedo, sLinear), inUv);
    vec3 lit = inColor.rgb * texel.rgb * (inAmbient + 0.85 * ndotl);
    outHdrColor = vec4(lit, 1.0);
}
