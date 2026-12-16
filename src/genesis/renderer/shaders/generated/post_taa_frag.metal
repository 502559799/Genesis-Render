#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct FgParams
{
    float4x4 u_fg_inv_proj;
    float4x4 u_fg_proj;
    float4 u_fg0;
    float4 u_fg1;
    float4 u_fg2;
    float4 u_fg3;
    float4 u_fg4;
    float4 u_fg5;
};

struct main0_out
{
    float4 out_color [[color(0)]];
};

struct main0_in
{
    float2 v_uv [[user(locn0)]];
};

static inline __attribute__((always_inline))
float3 taaToneWeight(thread const float3& c)
{
    float3 clamped = fast::clamp(c, float3(0.0), float3(64.0));
    float m = fast::max(clamped.x, fast::max(clamped.y, clamped.z));
    return clamped / float3(1.0 + m);
}

static inline __attribute__((always_inline))
float3 taaRgbToYCoCg(thread const float3& c)
{
    float Y = dot(c, float3(0.25, 0.5, 0.25));
    float Co = dot(c, float3(0.5, 0.0, -0.5));
    float Cg = dot(c, float3(-0.25, 0.5, -0.25));
    return float3(Y, Co, Cg);
}

static inline __attribute__((always_inline))
float3 taaClipAABB(thread const float3& aabb_min, thread const float3& aabb_max, thread const float3& p_history)
{
    float3 center = (aabb_min + aabb_max) * 0.5;
    float3 extents = fast::max((aabb_max - aabb_min) * 0.5, float3(9.9999997473787516355514526367188e-06));
    float3 v_clip = p_history - center;
    float3 v_unit = abs(v_clip / extents);
    float max_unit = fast::max(v_unit.x, fast::max(v_unit.y, v_unit.z));
    if (max_unit > 1.0)
    {
        return center + (v_clip / float3(max_unit));
    }
    return p_history;
}

static inline __attribute__((always_inline))
float3 taaYCoCgToRgb(thread const float3& ycocg)
{
    float t = ycocg.x - ycocg.z;
    float r = t + ycocg.y;
    float g = ycocg.x + ycocg.z;
    float b = t - ycocg.y;
    return float3(r, g, b);
}

static inline __attribute__((always_inline))
float3 taaInvToneWeight(thread const float3& c)
{
    float3 s = fast::clamp(c, float3(0.0), float3(0.98500001430511474609375));
    float m = fast::max(s.x, fast::max(s.y, s.z));
    return s / float3(fast::max(1.0 - m, 0.014999999664723873138427734375));
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _196 [[buffer(0)]], texture2d<float> u_hdr_color [[texture(1)]], texture2d<float> u_taa_history [[texture(2)]], texture2d<float> u_scene_depth [[texture(3)]], sampler u_hdr_colorSmplr [[sampler(1)]], sampler u_taa_historySmplr [[sampler(2)]], sampler u_scene_depthSmplr [[sampler(3)]])
{
    main0_out out = {};
    float4 cur_sample = u_hdr_color.sample(u_hdr_colorSmplr, in.v_uv, level(0.0));
    float3 cur_rgb = fast::clamp(cur_sample.xyz, float3(0.0), float3(64.0));
    if (_196.u_fg1.w > 0.5)
    {
        out.out_color = float4(cur_rgb, cur_sample.w);
        return out;
    }
    float2 texel = fast::max(_196.u_fg0.xy, float2(9.9999997473787516355514526367188e-06));
    float3 m1 = float3(0.0);
    float3 m2 = float3(0.0);
    float3 box_min = float3(1000000000.0);
    float3 box_max = float3(-1000000000.0);
    float3 cross_avg_tw = float3(0.0);
    float best_depth = 2.0;
    float2 best_uv = in.v_uv;
    for (int dy = -1; dy <= 1; dy++)
    {
        for (int dx = -1; dx <= 1; dx++)
        {
            float2 suv = fast::clamp(in.v_uv + (float2(float(dx), float(dy)) * texel), float2(0.0), float2(1.0));
            float3 rgb = fast::clamp(u_hdr_color.sample(u_hdr_colorSmplr, suv, level(0.0)).xyz, float3(0.0), float3(64.0));
            float3 param = rgb;
            float3 tw = taaToneWeight(param);
            float3 param_1 = tw;
            float3 ycc = taaRgbToYCoCg(param_1);
            m1 += ycc;
            m2 += (ycc * ycc);
            box_min = fast::min(box_min, ycc);
            box_max = fast::max(box_max, ycc);
            if ((abs(dx) + abs(dy)) == 1)
            {
                cross_avg_tw += (tw * 0.25);
            }
            float d = u_scene_depth.sample(u_scene_depthSmplr, suv, level(0.0)).x;
            if (d < best_depth)
            {
                best_depth = d;
                best_uv = suv;
            }
        }
    }
    m1 /= float3(9.0);
    m2 /= float3(9.0);
    float3 sigma = sqrt(fast::max(m2 - (m1 * m1), float3(0.0)));
    float gamma = fast::clamp(_196.u_fg1.y, 0.5, 3.0);
    float3 clip_min = fast::max(box_min, m1 - (sigma * gamma));
    float3 clip_max = fast::min(box_max, m1 + (sigma * gamma));
    float2 unjit_uv = best_uv - _196.u_fg2.xy;
    float _375;
    if (_196.u_fg3.w > 0.5)
    {
        _375 = best_depth;
    }
    else
    {
        _375 = (best_depth * 2.0) - 1.0;
    }
    float ndc_z = _375;
    float4 clip = float4((unjit_uv * 2.0) - float2(1.0), ndc_z, 1.0);
    float4 world = _196.u_fg_inv_proj * clip;
    float2 prev_uv = unjit_uv;
    bool valid_history = false;
    if (abs(world.w) > 9.9999999747524270787835121154785e-07)
    {
        float _413 = world.w;
        float4 _414 = world;
        float3 _417 = _414.xyz / float3(_413);
        world.x = _417.x;
        world.y = _417.y;
        world.z = _417.z;
        float4 prev_clip = _196.u_fg_proj * float4(world.xyz, 1.0);
        if (prev_clip.w > 9.9999997473787516355514526367188e-06)
        {
            prev_uv = ((prev_clip.xy / float2(prev_clip.w)) * 0.5) + float2(0.5);
            valid_history = true;
        }
    }
    float2 velocity = prev_uv - unjit_uv;
    float2 hist_uv = in.v_uv + velocity;
    bool _459 = hist_uv.x < 0.0;
    bool _466;
    if (!_459)
    {
        _466 = hist_uv.x > 1.0;
    }
    else
    {
        _466 = _459;
    }
    bool _473;
    if (!_466)
    {
        _473 = hist_uv.y < 0.0;
    }
    else
    {
        _473 = _466;
    }
    bool _480;
    if (!_473)
    {
        _480 = hist_uv.y > 1.0;
    }
    else
    {
        _480 = _473;
    }
    if (_480)
    {
        valid_history = false;
    }
    float3 param_2 = cur_rgb;
    float3 cur_tw = taaToneWeight(param_2);
    float3 resolved_tw = cur_tw;
    if (valid_history)
    {
        float3 hist_rgb = fast::clamp(u_taa_history.sample(u_taa_historySmplr, hist_uv, level(0.0)).xyz, float3(0.0), float3(64.0));
        float3 param_3 = cur_tw;
        float3 cur_ycc = taaRgbToYCoCg(param_3);
        float3 param_4 = hist_rgb;
        float3 param_5 = taaToneWeight(param_4);
        float3 hist_ycc = taaRgbToYCoCg(param_5);
        float3 param_6 = clip_min;
        float3 param_7 = clip_max;
        float3 param_8 = hist_ycc;
        float3 clipped_hist = taaClipAABB(param_6, param_7, param_8);
        float speed_px = length(velocity / texel);
        float motion_factor = mix(1.0, 0.449999988079071044921875, fast::clamp(speed_px / 24.0, 0.0, 1.0));
        float base_blend = fast::clamp(_196.u_fg1.x, 0.0, 0.959999978542327880859375);
        float weight = base_blend * motion_factor;
        float3 blended_ycc = mix(cur_ycc, clipped_hist, float3(weight));
        float3 param_9 = blended_ycc;
        resolved_tw = fast::clamp(taaYCoCgToRgb(param_9), float3(0.0), float3(0.98500001430511474609375));
    }
    float sharpen = fast::clamp(_196.u_fg1.z, 0.0, 0.5);
    if (sharpen > 0.001000000047497451305389404296875)
    {
        float3 detail = cur_tw - cross_avg_tw;
        resolved_tw = fast::clamp(resolved_tw + (detail * sharpen), float3(0.0), float3(0.98500001430511474609375));
    }
    float3 param_10 = resolved_tw;
    float3 resolved = fast::clamp(taaInvToneWeight(param_10), float3(0.0), float3(64.0));
    out.out_color = float4(resolved, cur_sample.w);
    return out;
}

