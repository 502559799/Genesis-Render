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

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _34 [[buffer(0)]], texture2d<float> u_fg_texture [[texture(1)]], sampler u_fg_textureSmplr [[sampler(1)]])
{
    main0_out out = {};
    float3 color = u_fg_texture.sample(u_fg_textureSmplr, in.v_uv).xyz;
    float luminance = dot(color, float3(0.2125999927520751953125, 0.715200006961822509765625, 0.072200000286102294921875));
    float threshold = _34.u_fg1.z;
    float knee = fast::max(_34.u_fg4.z, 0.001000000047497451305389404296875);
    float soft = fast::clamp((luminance - threshold) + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / ((4.0 * knee) + 9.9999997473787516355514526367188e-05);
    float contribution = fast::max(soft, luminance - threshold) / fast::max(luminance, 9.9999997473787516355514526367188e-05);
    contribution = fast::clamp(contribution, 0.0, 8.0);
    out.out_color = float4(color * contribution, 1.0);
    return out;
}

