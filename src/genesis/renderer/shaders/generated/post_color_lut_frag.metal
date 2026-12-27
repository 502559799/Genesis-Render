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
float3 gsLinearToSrgb(thread const float3& c)
{
    float3 lo = c * 12.9200000762939453125;
    float3 hi = (powr(fast::max(c, float3(0.0)), float3(0.4166666567325592041015625)) * 1.05499994754791259765625) - float3(0.054999999701976776123046875);
    return select(hi, lo, c <= float3(0.003130800090730190277099609375));
}

static inline __attribute__((always_inline))
float3 gsSrgbToLinear(thread const float3& c)
{
    float3 lo = c / float3(12.9200000762939453125);
    float3 hi = powr((c + float3(0.054999999701976776123046875)) / float3(1.05499994754791259765625), float3(2.400000095367431640625));
    return select(hi, lo, c <= float3(0.040449999272823333740234375));
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _84 [[buffer(0)]], texture2d<float> u_hdr_color [[texture(1)]], texture2d<float> u_ao_texture [[texture(2)]], sampler u_hdr_colorSmplr [[sampler(1)]], sampler u_ao_textureSmplr [[sampler(2)]])
{
    main0_out out = {};
    float4 src = u_hdr_color.sample(u_hdr_colorSmplr, in.v_uv, level(0.0));
    float n = _84.u_fg1.y;
    bool srgb = _84.u_fg1.z > 0.5;
    float3 key = fast::clamp(src.xyz, float3(0.0), float3(1.0));
    float3 _108;
    if (srgb)
    {
        float3 param = key;
        _108 = gsLinearToSrgb(param);
    }
    else
    {
        _108 = key;
    }
    float3 p = _108 * (n - 1.0);
    float2 base = (p.xy + float2(0.5)) / float2(n * n, n);
    float slice = floor(p.z);
    float3 lo = u_ao_texture.sample(u_ao_textureSmplr, (base + float2(slice / n, 0.0)), level(0.0)).xyz;
    float3 hi = u_ao_texture.sample(u_ao_textureSmplr, (base + float2(fast::min(slice + 1.0, n - 1.0) / n, 0.0)), level(0.0)).xyz;
    float3 grade = mix(lo, hi, float3(fract(p.z)));
    if (srgb)
    {
        float3 param_1 = grade;
        grade = gsSrgbToLinear(param_1);
    }
    out.out_color = float4(mix(src.xyz, grade, float3(fast::clamp(_84.u_fg1.x, 0.0, 1.0))), src.w);
    return out;
}
