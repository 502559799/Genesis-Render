/*
 * Genesis Render - Temporal Anti-Aliasing (TAA) resolve pass.
 *
 * Uses 3x3 closest-depth dilation for sharp foreground reprojection,
 * unjittered inverse/previous view-projection matrices in FgParams,
 * Karis-weighted YCoCg 3x3 variance clipping (anti-ghosting), velocity-
 * adaptive history blending, and optional contrast-preserving sharpening.
 *
 * FgParams layout:
 *   u_fg_inv_proj : current unjittered inverse(view_projection)
 *   u_fg_proj     : previous unjittered view_projection
 *   u_fg0         : xy = texel (1/w, 1/h), z = near, w = far
 *   u_fg1         : x = history blend [0..0.96], y = variance gamma [0.75..2.5],
 *                   z = sharpen [0..0.5], w = reset history (1 = first frame)
 *   u_fg2         : xy = current jitter_uv, zw = previous jitter_uv
 *   u_fg3         : w = depth_zero_to_one (1 for VK/Metal/WebGPU, 0 for OpenGL)
 */
#include "common/genesis_shader.h"
#include "common/fg_params.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_hdr_color);
GS_TEX2D(0, 2, u_taa_history);
GS_TEX2D(0, 3, u_scene_depth);

vec3 taaRgbToYCoCg(vec3 c)
{
    float Y = dot(c, vec3(0.25, 0.5, 0.25));
    float Co = dot(c, vec3(0.5, 0.0, -0.5));
    float Cg = dot(c, vec3(-0.25, 0.5, -0.25));
    return vec3(Y, Co, Cg);
}

vec3 taaYCoCgToRgb(vec3 ycocg)
{
    float t = ycocg.x - ycocg.z;
    float r = t + ycocg.y;
    float g = ycocg.x + ycocg.z;
    float b = t - ycocg.y;
    return vec3(r, g, b);
}

vec3 taaToneWeight(vec3 c)
{
    vec3 clamped = clamp(c, vec3(0.0), vec3(64.0));
    float m = max(clamped.r, max(clamped.g, clamped.b));
    return clamped / (1.0 + m);
}

vec3 taaInvToneWeight(vec3 c)
{
    vec3 s = clamp(c, vec3(0.0), vec3(0.985));
    float m = max(s.r, max(s.g, s.b));
    return s / max(1.0 - m, 0.015);
}

vec3 taaClipAABB(vec3 aabb_min, vec3 aabb_max, vec3 p_history)
{
    vec3 center = 0.5 * (aabb_min + aabb_max);
    vec3 extents = max(0.5 * (aabb_max - aabb_min), vec3(1e-5));
    vec3 v_clip = p_history - center;
    vec3 v_unit = abs(v_clip / extents);
    float max_unit = max(v_unit.x, max(v_unit.y, v_unit.z));
    if (max_unit > 1.0)
        return center + v_clip / max_unit;
    return p_history;
}

void main()
{
    vec4 cur_sample = textureLod(u_hdr_color, v_uv, 0.0);
    vec3 cur_rgb = clamp(cur_sample.rgb, vec3(0.0), vec3(64.0));
    if (u_fg1.w > 0.5)
    {
        out_color = vec4(cur_rgb, cur_sample.a);
        return;
    }

    vec2 texel = max(u_fg0.xy, vec2(1e-5));
    vec3 m1 = vec3(0.0);
    vec3 m2 = vec3(0.0);
    vec3 box_min = vec3(1e9);
    vec3 box_max = vec3(-1e9);
    vec3 cross_avg_tw = vec3(0.0);

    float best_depth = 2.0;
    vec2 best_uv = v_uv;

    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            vec2 suv = clamp(v_uv + vec2(float(dx), float(dy)) * texel, vec2(0.0), vec2(1.0));
            vec3 rgb = clamp(textureLod(u_hdr_color, suv, 0.0).rgb, vec3(0.0), vec3(64.0));
            vec3 tw = taaToneWeight(rgb);
            vec3 ycc = taaRgbToYCoCg(tw);
            m1 += ycc;
            m2 += ycc * ycc;
            box_min = min(box_min, ycc);
            box_max = max(box_max, ycc);
            if (abs(dx) + abs(dy) == 1)
                cross_avg_tw += tw * 0.25;

            float d = textureLod(u_scene_depth, suv, 0.0).r;
            if (d < best_depth)
            {
                best_depth = d;
                best_uv = suv;
            }
        }
    }

    m1 /= 9.0;
    m2 /= 9.0;
    vec3 sigma = sqrt(max(m2 - m1 * m1, vec3(0.0)));
    float gamma = clamp(u_fg1.y, 0.5, 3.0);
    vec3 clip_min = max(box_min, m1 - gamma * sigma);
    vec3 clip_max = min(box_max, m1 + gamma * sigma);

    // Reproject dilated foreground sample using unjittered inverse/prev VP.
    vec2 unjit_uv = best_uv - u_fg2.xy;
    float ndc_z = (u_fg3.w > 0.5) ? best_depth : best_depth * 2.0 - 1.0;
    vec4 clip = vec4(unjit_uv * 2.0 - 1.0, ndc_z, 1.0);
    vec4 world = u_fg_inv_proj * clip;
    vec2 prev_uv = unjit_uv;
    bool valid_history = false;
    if (abs(world.w) > 1e-6)
    {
        world.xyz /= world.w;
        vec4 prev_clip = u_fg_proj * vec4(world.xyz, 1.0);
        if (prev_clip.w > 1e-5)
        {
            prev_uv = (prev_clip.xy / prev_clip.w) * 0.5 + 0.5;
            valid_history = true;
        }
    }

    vec2 velocity = prev_uv - unjit_uv;
    vec2 hist_uv = v_uv + velocity;
    if (hist_uv.x < 0.0 || hist_uv.x > 1.0 || hist_uv.y < 0.0 || hist_uv.y > 1.0)
        valid_history = false;

    vec3 cur_tw = taaToneWeight(cur_rgb);
    vec3 resolved_tw = cur_tw;
    if (valid_history)
    {
        vec3 hist_rgb = clamp(textureLod(u_taa_history, hist_uv, 0.0).rgb, vec3(0.0), vec3(64.0));
        vec3 cur_ycc = taaRgbToYCoCg(cur_tw);
        vec3 hist_ycc = taaRgbToYCoCg(taaToneWeight(hist_rgb));
        vec3 clipped_hist = taaClipAABB(clip_min, clip_max, hist_ycc);

        // Reduce history weight under fast camera motion to keep edges crisp.
        float speed_px = length(velocity / texel);
        float motion_factor = mix(1.0, 0.45, clamp(speed_px / 24.0, 0.0, 1.0));
        float base_blend = clamp(u_fg1.x, 0.0, 0.96);
        float weight = base_blend * motion_factor;

        vec3 blended_ycc = mix(cur_ycc, clipped_hist, weight);
        resolved_tw = clamp(taaYCoCgToRgb(blended_ycc), vec3(0.0), vec3(0.985));
    }

    // Optional mild contrast-preserving sharpen in tone-weighted space (bounded, firefly-safe).
    float sharpen = clamp(u_fg1.z, 0.0, 0.5);
    if (sharpen > 0.001)
    {
        vec3 detail = cur_tw - cross_avg_tw;
        resolved_tw = clamp(resolved_tw + detail * sharpen, vec3(0.0), vec3(0.985));
    }

    vec3 resolved = clamp(taaInvToneWeight(resolved_tw), vec3(0.0), vec3(64.0));
    out_color = vec4(resolved, cur_sample.a);
}
