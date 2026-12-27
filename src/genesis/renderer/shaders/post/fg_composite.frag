/*
 * FrameGraph final composite: HDR scene + SSAO + Bloom, then exposure,
 * tone mapping and gamma/colour output.  This is the FrameGraph-path
 * equivalent of the legacy single-pass post/effects.frag present blit, with
 * explicit texture inputs for the multi-pass effect chain.
 *
 * Parameters (FgParams):
 *   u_fg2.z exposure, u_fg2.w gamma
 *   u_fg3.x tonemap (0 none, 1 reinhard, 2 ACES), u_fg3.y flip uv.y,
 *   u_fg3.z bloom strength, u_fg3.w depth-zero-to-one (unused here)
 *   u_fg4.x AO enabled, u_fg4.y bloom enabled, u_fg4.z AO strength, u_fg4.w vignette
 */
#include "common/genesis_shader.h"
#include "common/fg_params.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_hdr_color);
GS_TEX2D(0, 2, u_ao_texture);
GS_TEX2D(0, 3, u_bloom_texture);

vec3 fgACESFilm(vec3 x)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

void main()
{
    vec2 uv = v_uv;
    if (u_fg3.y > 0.5)
        uv.y = 1.0 - uv.y;

    vec3 color = texture(u_hdr_color, uv).rgb;

    if (u_fg4.x > 0.5)
    {
        float ao = texture(u_ao_texture, uv).r;
        float strength = clamp(u_fg4.z, 0.0, 1.0);
        color *= mix(1.0, ao, strength);
    }

    if (u_fg4.y > 0.5)
    {
        vec3 bloom = texture(u_bloom_texture, uv).rgb;
        color += bloom * max(u_fg3.z, 0.0);
    }

    // Exposure.
    color *= max(u_fg2.z, 0.001);

    // Tone map (linear HDR -> LDR).
    float mode = u_fg3.x;
    if (mode > 1.5)
        color = fgACESFilm(color);
    else if (mode > 0.5)
        color = color / (color + vec3(1.0)); // Reinhard
    else
        color = clamp(color, 0.0, 1.0);

    // Subtle vignette (x = strength in u_fg4.w).
    float vignette = u_fg4.w;
    if (vignette > 0.001)
    {
        vec2 q = v_uv * (1.0 - v_uv.yx);
        float v = pow(clamp(q.x * q.y * 16.0, 0.0, 1.0), 0.25);
        color *= mix(1.0, v, vignette);
    }

    // Gamma / display encoding (the engine works in linear and does not use
    // an sRGB swapchain format, matching the legacy present pass).
    vec3 lin = max(color, vec3(0.0));
    if (u_fg2.w <= 0.0)
    {
        vec3 lo = lin * 12.92;
        vec3 hi = 1.055 * pow(max(lin, vec3(1e-6)), vec3(1.0 / 2.4)) - vec3(0.055);
        color = mix(lo, hi, step(vec3(0.0031308), lin));
    }
    else
    {
        float gamma = max(u_fg2.w, 0.1);
        color = pow(lin, vec3(1.0 / gamma));
    }

    out_color = vec4(color, 1.0);
}
