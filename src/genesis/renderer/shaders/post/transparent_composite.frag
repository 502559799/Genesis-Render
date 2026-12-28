// Depth-aware bilateral upsample for half-resolution transparent particles.
// Color stores premultiplied emission, alpha stores accumulated transmittance.
#include "common/genesis_shader.h"
#include "common/fg_params.h"
#include "common/depth_fade.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_hdr_color);
GS_TEX2D(0, 2, u_taa_history);
GS_TEX2D(0, 3, u_scene_depth);

float eyeDepthSafe(float z, vec4 coeff)
{
    return z >= 1.0 ? 1e4 : max(0.01, gsEyeDistance(z, coeff));
}

void main()
{
    vec2 inv_half = u_fg0.xy;
    vec2 half_dim = u_fg0.zw;
    vec2 lo = 0.5 * inv_half;
    vec2 hi = vec2(1.0) - lo;

    vec2 hp = v_uv * half_dim - 0.5;
    vec2 base = floor(hp);
    vec2 f = clamp(hp - base, vec2(0.0), vec2(1.0));

    vec2 uv00 = clamp((base + vec2(0.5, 0.5)) * inv_half, lo, hi);
    vec2 uv10 = clamp((base + vec2(1.5, 0.5)) * inv_half, lo, hi);
    vec2 uv01 = clamp((base + vec2(0.5, 1.5)) * inv_half, lo, hi);
    vec2 uv11 = clamp((base + vec2(1.5, 1.5)) * inv_half, lo, hi);

    float d_full = eyeDepthSafe(textureLod(u_scene_depth, v_uv, 0.0).r, u_fg1);
    float sharp = max(u_fg2.x, 0.0);

    float d00 = eyeDepthSafe(textureLod(u_scene_depth, uv00, 0.0).r, u_fg1);
    float d10 = eyeDepthSafe(textureLod(u_scene_depth, uv10, 0.0).r, u_fg1);
    float d01 = eyeDepthSafe(textureLod(u_scene_depth, uv01, 0.0).r, u_fg1);
    float d11 = eyeDepthSafe(textureLod(u_scene_depth, uv11, 0.0).r, u_fg1);

    float r00 = abs(d_full - d00) / max(0.25, min(d_full, d00));
    float r10 = abs(d_full - d10) / max(0.25, min(d_full, d10));
    float r01 = abs(d_full - d01) / max(0.25, min(d_full, d01));
    float r11 = abs(d_full - d11) / max(0.25, min(d_full, d11));

    float w00 = (1.0 - f.x) * (1.0 - f.y) / (1.0 + r00 * r00 * sharp);
    float w10 = f.x * (1.0 - f.y) / (1.0 + r10 * r10 * sharp);
    float w01 = (1.0 - f.x) * f.y / (1.0 + r01 * r01 * sharp);
    float w11 = f.x * f.y / (1.0 + r11 * r11 * sharp);
    float wsum = w00 + w10 + w01 + w11;

    vec4 c00 = textureLod(u_hdr_color, uv00, 0.0);
    vec4 c10 = textureLod(u_hdr_color, uv10, 0.0);
    vec4 c01 = textureLod(u_hdr_color, uv01, 0.0);
    vec4 c11 = textureLod(u_hdr_color, uv11, 0.0);
    vec4 result = wsum > 1e-5
        ? (c00 * w00 + c10 * w10 + c01 * w01 + c11 * w11) / wsum
        : textureLod(u_hdr_color, v_uv, 0.0);

    if (u_fg2.y > 0.5)
    {
        out_color = vec4(max(result.rgb, vec3(0.0)), 1.0);
        return;
    }
    out_color = vec4(max(result.rgb, vec3(0.0)), clamp(result.a, 0.0, 1.0));
}
