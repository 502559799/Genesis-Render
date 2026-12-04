#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct HybridFrame
{
    float4x4 view_projection;
};

struct main0_out
{
    float3 v_world_position [[user(locn0)]];
    float3 v_world_normal [[user(locn1)]];
    float4 gl_Position [[position]];
};

struct main0_in
{
    float3 a_position [[attribute(0)]];
    float3 a_normal [[attribute(1)]];
};

vertex main0_out main0(main0_in in [[stage_in]], constant HybridFrame& frame [[buffer(0)]])
{
    main0_out out = {};
    out.v_world_position = in.a_position;
    out.v_world_normal = in.a_normal;
    out.gl_Position = frame.view_projection * float4(in.a_position, 1.0);
    out.gl_Position.y = -(out.gl_Position.y);    // Invert Y-axis for Metal
    return out;
}
