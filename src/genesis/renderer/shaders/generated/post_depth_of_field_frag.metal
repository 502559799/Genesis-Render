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
float3 viewPosition(thread const float2& uv, texture2d<float> u_scene_depth, sampler u_scene_depthSmplr, constant FgParams& _36)
{
    float d = u_scene_depth.sample(u_scene_depthSmplr, uv, level(0.0)).x;
    float _46;
    if (_36.u_fg3.w > 0.5)
    {
        _46 = d;
    }
    else
    {
        _46 = (2.0 * d) - 1.0;
    }
    float z = _46;
    float4 p = _36.u_fg_inv_proj * float4((uv * 2.0) - float2(1.0), z, 1.0);
    return p.xyz / float3(fast::max(p.w, 9.9999999747524270787835121154785e-07));
}

static inline __attribute__((always_inline))
float circleOfConfusion(thread const float& z, constant FgParams& _36)
{
    float delta = z - fast::max(_36.u_fg1.x, _36.u_fg0.z);
    float distanceToBand = fast::max(0.0, abs(delta) - (fast::max(_36.u_fg1.y, 0.0) * 0.5));
    float radius = (fast::clamp(_36.u_fg1.z, 0.0, 80.0) * distanceToBand) / fast::max(z, 0.001000000047497451305389404296875);
    return (sign(delta) * fast::min(radius, fast::clamp(_36.u_fg1.w, 0.0, 16.0))) / (1080.0 * _36.u_fg0.y);
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _36 [[buffer(0)]], texture2d<float> u_hdr_color [[texture(1)]], texture2d<float> u_scene_depth [[texture(3)]], sampler u_hdr_colorSmplr [[sampler(1)]], sampler u_scene_depthSmplr [[sampler(3)]])
{
    main0_out out = {};
    float4 center = u_hdr_color.sample(u_hdr_colorSmplr, in.v_uv, level(0.0));
    float2 param = in.v_uv;
    float param_1 = -viewPosition(param, u_scene_depth, u_scene_depthSmplr, _36).z;
    float coc = circleOfConfusion(param_1, _36);
    float radius = abs(coc);
    out.out_color = center;
    if (radius < 0.5)
    {
        return out;
    }
    float3 sum = center.xyz;
    float total = 1.0;
    float2 dir = float2(1.0, 0.0);
    for (int i = 0; i < 16; i++)
    {
        float r = radius * sqrt((float(i) + 0.5) / 16.0);
        float2 uv = in.v_uv + ((dir * r) * _36.u_fg0.xy);
        uv = (floor(uv / _36.u_fg0.xy) + float2(0.5)) * _36.u_fg0.xy;
        float2 param_2 = uv;
        float param_3 = -viewPosition(param_2, u_scene_depth, u_scene_depthSmplr, _36).z;
        float sampleCoc = circleOfConfusion(param_3, _36);
        float w = smoothstep(-0.5, 0.5, (sign(coc) * sampleCoc) - r);
        sum += (u_hdr_color.sample(u_hdr_colorSmplr, uv, level(0.0)).xyz * w);
        total += w;
        dir = float2x2(float2(-0.737369000911712646484375, 0.67549002170562744140625), float2(-0.67549002170562744140625, -0.737369000911712646484375)) * dir;
    }
    float3 _254 = mix(center.xyz, sum / float3(total), float3(smoothstep(0.5, 1.5, radius)));
    out.out_color.x = _254.x;
    out.out_color.y = _254.y;
    out.out_color.z = _254.z;
    return out;
}
