#version 460
#extension GL_EXT_nonuniform_qualifier : require

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 viewProj;
    vec4 cameraPosAndTime;
    vec4 lightDirAndAmbient;
    mat4 invViewProj;
    vec4 invViewportAndFlags;
    uvec4 bindlessSlots;
} uCam;

struct PbrMaterialGpu {
    uvec4 slotInfo;
    uvec4 extraSlots;
    vec4 baseTint;
    vec4 pbrParams;
    vec4 emissiveAndScales;
    vec4 occlusionAndAlpha;
    vec4 clearcoatAndTransmission;
    vec4 volumeAttenuation;
    vec4 sheenColorAndRough;
    vec4 iridescenceAndAniso;
};

layout(set = 1, binding = 0) uniform texture2D uBindlessTex[];
layout(set = 1, binding = 2) uniform sampler uBindlessSamplers[];
layout(std430, set = 1, binding = 3) readonly buffer MaterialTableBuf {
    PbrMaterialGpu materials[];
} uBindlessMatBuf[];

layout(location = 0) in vec2 inUv;
layout(location = 1) flat in uint inInstancePlus1;
layout(location = 2) flat in uint inLodAndMat;

layout(location = 0) out uvec2 outVis;

void main() {
    uint matBufSlot = uCam.bindlessSlots.z;
    uint matCount = max(1u, uCam.bindlessSlots.w);
    uint matIdx = min(inLodAndMat & 0xFFFFu, matCount - 1u);

    PbrMaterialGpu mat = uBindlessMatBuf[nonuniformEXT(matBufSlot)].materials[matIdx];
    uint albSlot = mat.slotInfo.x;
    uint sampSlot = mat.slotInfo.z;
    uint alphaMode = mat.extraSlots.w;

    if (alphaMode == 1u) {
        float texAlpha = texture(
            sampler2D(uBindlessTex[nonuniformEXT(albSlot)],
                      uBindlessSamplers[nonuniformEXT(sampSlot)]),
            inUv).a;
        float alpha = texAlpha * mat.baseTint.a;
        if (alpha < mat.occlusionAndAlpha.y) {
            discard;
        }
    }

    uint lodLevel = (inLodAndMat >> 30u) & 3u;
    uint primAndLod = (uint(gl_PrimitiveID) & 0x3FFFFFFFu) | (lodLevel << 30u);
    outVis = uvec2(inInstancePlus1, primAndLod);
}
