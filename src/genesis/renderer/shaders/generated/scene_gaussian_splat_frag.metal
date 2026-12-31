#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct main0_out
{
    float4 out_color [[color(0)]];
};

struct main0_in
{
    float2 v_sigma_uv [[user(locn0)]];
    float4 v_color [[user(locn1)]];
    float2 v_alpha_limits [[user(locn2)]];
};

fragment main0_out main0(main0_in in [[stage_in]])
{
    main0_out out = {};
    float r2 = dot(in.v_sigma_uv, in.v_sigma_uv);
    if (r2 > 11.1000003814697265625)
    {
        discard_fragment();
    }
    float raw_alpha = in.v_color.w * exp((-0.5) * r2);
    if (raw_alpha < in.v_alpha_limits.x)
    {
        discard_fragment();
    }
    float a = fast::min(in.v_alpha_limits.y, raw_alpha);
    out.out_color = float4(in.v_color.xyz * a, a);
    return out;
}
