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
float3 fgACESFilm(thread const float3& x)
{
    return fast::clamp((x * ((x * 2.5099999904632568359375) + float3(0.02999999932944774627685546875))) / ((x * ((x * 2.4300000667572021484375) + float3(0.589999973773956298828125))) + float3(0.14000000059604644775390625)), float3(0.0), float3(1.0));
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _50 [[buffer(0)]], texture2d<float> u_hdr_color [[texture(1)]], texture2d<float> u_ao_texture [[texture(2)]], texture2d<float> u_bloom_texture [[texture(3)]], sampler u_hdr_colorSmplr [[sampler(1)]], sampler u_ao_textureSmplr [[sampler(2)]], sampler u_bloom_textureSmplr [[sampler(3)]])
{
    main0_out out = {};
    float2 uv = in.v_uv;
    if (_50.u_fg3.y > 0.5)
    {
        uv.y = 1.0 - uv.y;
    }
    float3 color = u_hdr_color.sample(u_hdr_colorSmplr, uv).xyz;
    if (_50.u_fg4.x > 0.5)
    {
        float ao = u_ao_texture.sample(u_ao_textureSmplr, uv).x;
        float strength = fast::clamp(_50.u_fg4.z, 0.0, 1.0);
        color *= mix(1.0, ao, strength);
    }
    if (_50.u_fg4.y > 0.5)
    {
        float3 bloom = u_bloom_texture.sample(u_bloom_textureSmplr, uv).xyz;
        color += (bloom * fast::max(_50.u_fg3.z, 0.0));
    }
    color *= fast::max(_50.u_fg2.z, 0.001000000047497451305389404296875);
    float mode = _50.u_fg3.x;
    if (mode > 1.5)
    {
        float3 param = color;
        color = fgACESFilm(param);
    }
    else
    {
        if (mode > 0.5)
        {
            color /= (color + float3(1.0));
        }
        else
        {
            color = fast::clamp(color, float3(0.0), float3(1.0));
        }
    }
    float vignette = _50.u_fg4.w;
    if (vignette > 0.001000000047497451305389404296875)
    {
        float2 q = in.v_uv * (float2(1.0) - in.v_uv.yx);
        float v = powr(fast::clamp((q.x * q.y) * 16.0, 0.0, 1.0), 0.25);
        color *= mix(1.0, v, vignette);
    }
    float gamma = fast::max(_50.u_fg2.w, 0.100000001490116119384765625);
    color = powr(fast::max(color, float3(0.0)), float3(1.0 / gamma));
    out.out_color = float4(color, 1.0);
    return out;
}

