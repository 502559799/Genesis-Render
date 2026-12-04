#version 410 core
layout(location=0) out vec4 frag_color;
#define PIXEL_X uint(gl_FragCoord.x)
#define PIXEL_Y uint(gl_FragCoord.y)
layout(std140) uniform HybridDenoiseParams { uvec4 sizes; vec4 settings; } params;
uniform sampler2D raw_color, u_denoise_position, u_denoise_normal;
#define INPUT(uv, i) texelFetch(raw_color, uv, 0)
vec4 decodeRGBA(uint v) {
    return vec4(v & 255u, (v >> 8u) & 255u, (v >> 16u) & 255u, 255u) / 255.0;
}
#define WRITE_PACKED(i,c) frag_color = decodeRGBA(c)
