#version 450

layout(location = 0) in vec4 vCurrClip;
layout(location = 1) in vec4 vPrevClip;

layout(location = 0) out vec2 outVelocity;

void main() {
    vec2 currNdc = vCurrClip.xy / max(abs(vCurrClip.w), 1e-6) * (vCurrClip.w < 0.0 ? -1.0 : 1.0);
    vec2 prevNdc = vPrevClip.xy / max(abs(vPrevClip.w), 1e-6) * (vPrevClip.w < 0.0 ? -1.0 : 1.0);

    // Match negative-height viewport UV mapping: u = ndc.x * 0.5 + 0.5, v = 0.5 - ndc.y * 0.5
    vec2 currUv = vec2(currNdc.x * 0.5 + 0.5, 0.5 - currNdc.y * 0.5);
    vec2 prevUv = vec2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);

    // Screen-space UV motion vector: prevUv = currUv - outVelocity
    vec2 vel = currUv - prevUv;
    outVelocity = clamp(vel, vec2(-2.0), vec2(2.0));
}
