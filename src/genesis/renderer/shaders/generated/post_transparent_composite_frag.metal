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
float gsEyeDistance(thread const float& z, thread const float4& coeff)
{
    return (-((z * coeff.x) + coeff.y)) / ((z * coeff.z) + coeff.w);
}

static inline __attribute__((always_inline))
float eyeDepthSafe(thread const float& z, thread const float4& coeff)
{
    float _46;
    if (z >= 1.0)
    {
        _46 = 10000.0;
    }
    else
    {
        float param = z;
        float4 param_1 = coeff;
        _46 = fast::max(0.00999999977648258209228515625, gsEyeDistance(param, param_1));
    }
    return _46;
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _67 [[buffer(0)]], texture2d<float> u_hdr_color [[texture(1)]], texture2d<float> u_scene_depth [[texture(3)]], sampler u_hdr_colorSmplr [[sampler(1)]], sampler u_scene_depthSmplr [[sampler(3)]])
{
    main0_out out = {};
    float2 inv_half = _67.u_fg0.xy;
    float2 half_dim = _67.u_fg0.zw;
    float2 lo = inv_half * 0.5;
    float2 hi = float2(1.0) - lo;
    float2 hp = (in.v_uv * half_dim) - float2(0.5);
    float2 base = floor(hp);
    float2 f = fast::clamp(hp - base, float2(0.0), float2(1.0));
    float2 uv00 = fast::clamp((base + float2(0.5)) * inv_half, lo, hi);
    float2 uv10 = fast::clamp((base + float2(1.5, 0.5)) * inv_half, lo, hi);
    float2 uv01 = fast::clamp((base + float2(0.5, 1.5)) * inv_half, lo, hi);
    float2 uv11 = fast::clamp((base + float2(1.5)) * inv_half, lo, hi);
    float param = u_scene_depth.sample(u_scene_depthSmplr, in.v_uv, level(0.0)).x;
    float4 param_1 = _67.u_fg1;
    float d_full = eyeDepthSafe(param, param_1);
    float sharp = fast::max(_67.u_fg2.x, 0.0);
    float param_2 = u_scene_depth.sample(u_scene_depthSmplr, uv00, level(0.0)).x;
    float4 param_3 = _67.u_fg1;
    float d00 = eyeDepthSafe(param_2, param_3);
    float param_4 = u_scene_depth.sample(u_scene_depthSmplr, uv10, level(0.0)).x;
    float4 param_5 = _67.u_fg1;
    float d10 = eyeDepthSafe(param_4, param_5);
    float param_6 = u_scene_depth.sample(u_scene_depthSmplr, uv01, level(0.0)).x;
    float4 param_7 = _67.u_fg1;
    float d01 = eyeDepthSafe(param_6, param_7);
    float param_8 = u_scene_depth.sample(u_scene_depthSmplr, uv11, level(0.0)).x;
    float4 param_9 = _67.u_fg1;
    float d11 = eyeDepthSafe(param_8, param_9);
    float r00 = abs(d_full - d00) / fast::max(0.25, fast::min(d_full, d00));
    float r10 = abs(d_full - d10) / fast::max(0.25, fast::min(d_full, d10));
    float r01 = abs(d_full - d01) / fast::max(0.25, fast::min(d_full, d01));
    float r11 = abs(d_full - d11) / fast::max(0.25, fast::min(d_full, d11));
    float w00 = ((1.0 - f.x) * (1.0 - f.y)) / (1.0 + ((r00 * r00) * sharp));
    float w10 = (f.x * (1.0 - f.y)) / (1.0 + ((r10 * r10) * sharp));
    float w01 = ((1.0 - f.x) * f.y) / (1.0 + ((r01 * r01) * sharp));
    float w11 = (f.x * f.y) / (1.0 + ((r11 * r11) * sharp));
    float wsum = ((w00 + w10) + w01) + w11;
    float4 c00 = u_hdr_color.sample(u_hdr_colorSmplr, uv00, level(0.0));
    float4 c10 = u_hdr_color.sample(u_hdr_colorSmplr, uv10, level(0.0));
    float4 c01 = u_hdr_color.sample(u_hdr_colorSmplr, uv01, level(0.0));
    float4 c11 = u_hdr_color.sample(u_hdr_colorSmplr, uv11, level(0.0));
    float4 _328;
    if (wsum > 9.9999997473787516355514526367188e-06)
    {
        _328 = ((((c00 * w00) + (c10 * w10)) + (c01 * w01)) + (c11 * w11)) / float4(wsum);
    }
    else
    {
        _328 = u_hdr_color.sample(u_hdr_colorSmplr, in.v_uv, level(0.0));
    }
    float4 result = _328;
    if (_67.u_fg2.y > 0.5)
    {
        out.out_color = float4(fast::max(result.xyz, float3(0.0)), 1.0);
        return out;
    }
    out.out_color = float4(fast::max(result.xyz, float3(0.0)), fast::clamp(result.w, 0.0, 1.0));
    return out;
}
