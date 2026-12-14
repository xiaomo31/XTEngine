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

layout(set = 0, binding = 1) uniform OceanUBO {
    vec4 params0;        // x = timeSec, y = windSpeed, z = choppiness, w = waveAmplitude
    vec4 params1;        // x = waterLevel, y = turbidity, z = windDirX, w = windDirZ
    vec4 params2;        // x = patchSizeL, y = detailPatchSizeL, z = skyMode, w = cloudBlend
    vec4 sunColorAndDay; // rgb = physical sun color, w = dayFactor
    vec4 wakeParams;     // x = wakeOriginX, y = wakeOriginZ, z = wakeWorldSize, w = wakeEnabled
} uOcean;

layout(set = 0, binding = 2) uniform texture2D tDisplacement;
layout(set = 0, binding = 3) uniform sampler sWrapLinear;
layout(set = 0, binding = 9) uniform sampler sClampLinear;
layout(set = 0, binding = 10) uniform texture2D tWaterWake;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec2 outBaseXZ;
layout(location = 2) out float outWaveHeight;

const uint kGridRes = 160u;

vec2 Rotate37(vec2 v) {
    return vec2(v.x * 0.7986355 - v.y * 0.6018150, v.x * 0.6018150 + v.y * 0.7986355);
}

void main() {
    uint vIdx = uint(gl_VertexIndex);
    uint quadIdx = vIdx / 6u;
    uint corner = vIdx % 6u;

    uint qx = quadIdx % kGridRes;
    uint qz = quadIdx / kGridRes;

    // Two triangles per quad: (0,0)-(1,0)-(1,1) and (0,0)-(1,1)-(0,1)
    uint ox = (corner == 1u || corner == 2u || corner == 4u) ? 1u : 0u;
    uint oz = (corner == 2u || corner == 4u || corner == 5u) ? 1u : 0u;

    vec2 g = (vec2(float(qx + ox), float(qz + oz)) / float(kGridRes)) * 2.0 - vec2(1.0);

    // Non-linear radial spacing: centimeter-crisp waves near camera, smoothly reaching 225m horizon
    vec2 sg = sign(g);
    vec2 ag = abs(g);
    vec2 localXZ = sg * (ag * 3.0 + ag * ag * ag * 222.0);

    // Snap grid origin to coarse step so vertices stay rock-solid while moving camera
    vec2 camSnap = floor(uCam.cameraPosAndTime.xz * 2.0) * 0.5;
    vec2 worldXZ = camSnap + localXZ;
    float dist = length(worldXZ - uCam.cameraPosAndTime.xz);
    float distAtten = exp(-dist * 0.0085);

    float L1 = max(uOcean.params2.x, 4.0);
    float L2 = max(uOcean.params2.y, 2.0);
    vec2 uv1 = worldXZ / L1;
    vec2 uv2 = Rotate37(worldXZ) / L2 + vec2(0.37, 0.19);

    vec3 disp1 = textureLod(sampler2D(tDisplacement, sWrapLinear), uv1, 0.0).xyz;
    vec3 disp2 = textureLod(sampler2D(tDisplacement, sWrapLinear), uv2, 0.0).xyz * 0.32;
    vec3 totalDisp = (disp1 + disp2) * distAtten;

    // M27 / E14: Superimpose rolling-center 256x256 shallow-water Kelvin wake & ripple height
    if (uOcean.wakeParams.w > 0.5) {
        vec2 wakeUv = (worldXZ - uOcean.wakeParams.xy) / max(uOcean.wakeParams.z, 8.0) + vec2(0.5);
        if (wakeUv.x > 0.01 && wakeUv.x < 0.99 && wakeUv.y > 0.01 && wakeUv.y < 0.99) {
            vec2 edge = smoothstep(vec2(0.01), vec2(0.11), wakeUv) *
                        smoothstep(vec2(0.01), vec2(0.11), vec2(1.0) - wakeUv);
            float wakeH = textureLod(sampler2D(tWaterWake, sClampLinear), wakeUv, 0.0).r;
            totalDisp.y += wakeH * (edge.x * edge.y * 0.85);
        }
    }

    vec3 worldPos = vec3(worldXZ.x + totalDisp.x,
                         uOcean.params1.x + totalDisp.y,
                         worldXZ.y + totalDisp.z);

    outWorldPos = worldPos;
    outBaseXZ = worldXZ;
    outWaveHeight = totalDisp.y;
    gl_Position = uCam.viewProj * vec4(worldPos, 1.0);
}
