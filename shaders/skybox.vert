#version 450

layout(location = 0) out vec2 outUv;

void main() {
    vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    outUv = uv;
    // RHI Vulkan 后端使用负视口高度（NDC +Y 对应帧缓冲顶部 uv.y=0），z=1.0 贴合远平面供 Early-Z 剔除
    gl_Position = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 1.0, 1.0);
}
