#version 450

layout(location = 0) in vec2 inUv;
layout(location = 1) flat in uint inInstancePlus1;
layout(location = 2) flat in uint inLodAndMat;

layout(location = 0) out uvec2 outVis;

void main() {
    uint lodLevel = (inLodAndMat >> 30u) & 3u;
    uint primAndLod = (uint(gl_PrimitiveID) & 0x3FFFFFFFu) | (lodLevel << 30u);
    outVis = uvec2(inInstancePlus1, primAndLod);
}
