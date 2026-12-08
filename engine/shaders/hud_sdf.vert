#version 450

layout(location = 0) in vec2 inPixelPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColor;

layout(push_constant) uniform HudPC {
    vec2 invScreenSize;
    vec2 pad;
} pc;

layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColor;

void main() {
    vec2 ndc = vec2(inPixelPos.x * pc.invScreenSize.x * 2.0 - 1.0,
                    1.0 - inPixelPos.y * pc.invScreenSize.y * 2.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
    outUv = inUv;
    outColor = inColor;
}
