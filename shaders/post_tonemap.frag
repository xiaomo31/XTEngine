#version 450

layout(set = 0, binding = 0) uniform texture2D tHdrScene;
layout(set = 0, binding = 1) uniform sampler sLinear;
layout(set = 0, binding = 2) uniform texture2D tBloom;
layout(std430, set = 0, binding = 3) readonly buffer ExposureBuf {
    vec4 state;  // x = adaptedExposure (1.0 when disabled), y = avgLum, z = targetExp, w = init
} uExposure;
layout(set = 0, binding = 4) uniform texture3D tColorLut;
layout(set = 0, binding = 5) uniform PostGradingUBO {
    vec4 toneAndLut;      // x = toneMapMode (0=ACES,1=AgX,2=AgX-Punchy), y = lutStrength, z = lutSize, w = timeSec
    vec4 colorBalance;    // x = temperature [-1..1], y = tint [-1..1], z = saturation, w = contrast
    vec4 lensEffects;     // x = chromaticAberration, y = filmGrainStrength, z = pad, w = pad
} uGrading;

layout(push_constant) uniform PostPC {
    float exposure;
    float vignette;
    float gammaInv;
    float bloomIntensity;
} pc;

layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;

// ACES Filmic tone mapping curve (Narkowicz 2015)
vec3 ToneMapAces(vec3 hdr) {
    vec3 a = hdr * (2.51 * hdr + 0.03);
    vec3 b = hdr * (2.43 * hdr + 0.59) + 0.14;
    return clamp(a / b, 0.0, 1.0);
}

// AgX tone mapping (Troy Sobotka / Benjamin Wrensch approximation)
// Preserves hue smoothly in bright saturated HDR emitters (e.g. cyan/orange neon totems)
vec3 AgxDefaultContrastApprox(vec3 x) {
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return +15.5 * x4 * x2
           - 40.14 * x4 * x
           + 31.96 * x4
           - 6.868 * x2 * x
           + 0.4298 * x2
           + 0.1191 * x
           - 0.00232;
}

vec3 ToneMapAgX(vec3 val, bool punchy) {
    const mat3 agxMat = mat3(
        0.842479062253094,  0.0423282422610123, 0.0423756549057051,
        0.0784335999999992, 0.878468636469772,  0.0784336,
        0.0792237451477643, 0.0791661274605434, 0.879142973793104
    );
    const mat3 agxMatInv = mat3(
         1.19687900512017,   -0.0528968517574562, -0.0529716355144438,
        -0.0980208811401368,  1.15190312990417,   -0.0980434501171241,
        -0.0990297440797205, -0.0989611768448433,  1.15107367264116
    );

    const float minEv = -12.47393;
    const float maxEv = 4.026069;

    vec3 c = agxMat * max(val, vec3(0.0));
    c = clamp(log2(max(c, vec3(1e-6))), vec3(minEv), vec3(maxEv));
    c = (c - minEv) / (maxEv - minEv);
    c = AgxDefaultContrastApprox(c);
    c = agxMatInv * c;

    if (punchy) {
        vec3 luma = vec3(dot(c, vec3(0.2126, 0.7152, 0.0722)));
        c = pow(max(c, vec3(0.0)), vec3(1.18));
        c = mix(luma, c, 1.22);
    }
    return clamp(c, 0.0, 1.0);
}

float FilmGrainNoise(vec2 uv, float t) {
    vec2 p = uv * vec2(1280.0, 720.0) + vec2(fract(t * 17.31) * 97.0, fract(t * 29.73) * 131.0);
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))) * 2.0 - 1.0;
}

void main() {
    vec2 d = inUv - vec2(0.5);

    // Diagnostic passthrough mode (pc.exposure < 0.0): bypass Bloom, AutoExposure, Grading & ToneMap
    if (pc.exposure < 0.0) {
        vec3 sceneHdr = texture(sampler2D(tHdrScene, sLinear), inUv).rgb;
        vec3 dbg = clamp(sceneHdr, 0.0, 1.0);
        if (pc.gammaInv > 0.0) {
            dbg = pow(dbg, vec3(pc.gammaInv));
        }
        outColor = vec4(dbg, 1.0);
        return;
    }

    // Optional lens chromatic aberration (radial RGB dispersion strongest near frame corners)
    vec3 sceneHdr;
    float ca = uGrading.lensEffects.x;
    if (ca > 1e-4) {
        vec2 offset = d * (ca * 0.012 * dot(d, d) * 4.0);
        float r = texture(sampler2D(tHdrScene, sLinear), clamp(inUv + offset, vec2(0.0), vec2(1.0))).r;
        float g = texture(sampler2D(tHdrScene, sLinear), inUv).g;
        float b = texture(sampler2D(tHdrScene, sLinear), clamp(inUv - offset, vec2(0.0), vec2(1.0))).b;
        sceneHdr = vec3(r, g, b);
    } else {
        sceneHdr = texture(sampler2D(tHdrScene, sLinear), inUv).rgb;
    }

    if (pc.bloomIntensity > 0.0) {
        vec3 bloomHdr = texture(sampler2D(tBloom, sLinear), inUv).rgb;
        sceneHdr += bloomHdr * pc.bloomIntensity;
    }

    float effectiveExposure = pc.exposure * max(uExposure.state.x, 1e-4);
    vec3 hdr = sceneHdr * effectiveExposure;

    // White balance (temperature & tint) in linear HDR space when non-zero
    float temp = uGrading.colorBalance.x;
    float tint = uGrading.colorBalance.y;
    if (abs(temp) > 1e-4 || abs(tint) > 1e-4) {
        vec3 wb = vec3(1.0 + temp * 0.22 + tint * 0.08,
                       1.0 - tint * 0.14,
                       1.0 - temp * 0.22 + tint * 0.08);
        hdr *= max(wb, vec3(0.2));
    }

    // Select tone mapping operator: 0=ACES, 1=AgX, 2=AgX Punchy
    float tmMode = uGrading.toneAndLut.x;
    vec3 mapped;
    if (tmMode > 1.5) {
        mapped = ToneMapAgX(hdr, true);
    } else if (tmMode > 0.5) {
        mapped = ToneMapAgX(hdr, false);
    } else {
        mapped = ToneMapAces(hdr);
    }

    // Contrast & saturation grading when non-default
    float sat = uGrading.colorBalance.z;
    float con = uGrading.colorBalance.w;
    if (abs(con - 1.0) > 1e-4) {
        mapped = clamp((mapped - vec3(0.5)) * con + vec3(0.5), 0.0, 1.0);
    }
    if (abs(sat - 1.0) > 1e-4) {
        float luma = dot(mapped, vec3(0.2126, 0.7152, 0.0722));
        mapped = clamp(mix(vec3(luma), mapped, sat), 0.0, 1.0);
    }

    // Optional 3D Color Grading LUT (16x16x16 trilinear lookup in display-referred [0,1] space)
    float lutStrength = uGrading.toneAndLut.y;
    if (lutStrength > 1e-4) {
        float lutSize = max(uGrading.toneAndLut.z, 2.0);
        vec3 lutUv = (mapped * (lutSize - 1.0) + 0.5) / lutSize;
        vec3 graded = texture(sampler3D(tColorLut, sLinear), lutUv).rgb;
        mapped = mix(mapped, graded, clamp(lutStrength, 0.0, 1.0));
    }

    float vig = 1.0 - pc.vignette * dot(d, d);
    mapped = max(mapped * vig, vec3(0.0));

    // Optional subtle film grain
    float grain = uGrading.lensEffects.y;
    if (grain > 1e-4) {
        float n = FilmGrainNoise(inUv, uGrading.toneAndLut.w);
        float midWeight = 1.0 - abs(dot(mapped, vec3(0.299, 0.587, 0.114)) * 2.0 - 1.0);
        mapped = clamp(mapped + vec3(n * grain * (0.45 + 0.55 * midWeight)), 0.0, 1.0);
    }

    mapped = pow(mapped, vec3(pc.gammaInv));
    outColor = vec4(mapped, 1.0);
}
