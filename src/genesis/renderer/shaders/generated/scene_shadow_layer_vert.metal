#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct PushConstants
{
    float4x4 u_shadow_vp;
    float4x4 u_shadow_model;
};

struct main0_out
{
    float3 v_local [[user(locn0)]];
    float4 gl_Position [[position]];
};

struct main0_in
{
    float3 a_position [[attribute(0)]];
};

vertex main0_out main0(main0_in in [[stage_in]], constant PushConstants& _25 [[buffer(24)]])
{
    main0_out out = {};
    out.v_local = in.a_position;
    out.gl_Position = (_25.u_shadow_vp * _25.u_shadow_model) * float4(in.a_position, 1.0);
    out.gl_Position.y = -(out.gl_Position.y);    // Invert Y-axis for Metal
    return out;
}
