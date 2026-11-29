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

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _14 [[buffer(0)]], texture2d<float> u_fg_texture [[texture(1)]], sampler u_fg_textureSmplr [[sampler(1)]])
{
    main0_out out = {};
    float2 d = _14.u_fg2.xy;
    float3 c = u_fg_texture.sample(u_fg_textureSmplr, in.v_uv).xyz * 0.2270270287990570068359375;
    c += (u_fg_texture.sample(u_fg_textureSmplr, (in.v_uv + (d * 1.384615421295166015625))).xyz * 0.3162162303924560546875);
    c += (u_fg_texture.sample(u_fg_textureSmplr, (in.v_uv - (d * 1.384615421295166015625))).xyz * 0.3162162303924560546875);
    c += (u_fg_texture.sample(u_fg_textureSmplr, (in.v_uv + (d * 3.23076915740966796875))).xyz * 0.0702702701091766357421875);
    c += (u_fg_texture.sample(u_fg_textureSmplr, (in.v_uv - (d * 3.23076915740966796875))).xyz * 0.0702702701091766357421875);
    out.out_color = float4(c, 1.0);
    return out;
}

