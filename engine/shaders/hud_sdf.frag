#version 450

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;

layout(set = 0, binding = 0) uniform texture2D tBitmapAtlas;
layout(set = 0, binding = 1) uniform sampler sNearest;
layout(set = 0, binding = 2) uniform texture2D tSdfAtlas;
layout(set = 0, binding = 3) uniform sampler sLinear;

layout(location = 0) out vec4 outColor;

void main() {
    if (inUv.x < 0.0) {
        // E12 SDF Vector Font path (negative U encodes dynamic LRU R8Unorm SDF atlas coordinates)
        vec2 suv = vec2(-inUv.x, inUv.y);
        float sd = texture(sampler2D(tSdfAtlas, sLinear), suv).r;
        float w = clamp(fwidth(sd) * 0.85, 0.02, 0.20);
        float alpha = smoothstep(0.5 - w, 0.5 + w, sd);
        outColor = vec4(inColor.rgb, inColor.a * alpha);
    } else {
        // Legacy 5x7 ASCII bitmap + solid rect path (100% single-DrawCall compatible)
        vec4 tex = texture(sampler2D(tBitmapAtlas, sNearest), inUv);
        outColor = vec4(inColor.rgb * tex.rgb, inColor.a * tex.a);
    }
}
