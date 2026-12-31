#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct main0_out
{
    float2 v_sigma_uv [[user(locn0)]];
    float4 v_color [[user(locn1)]];
    float2 v_alpha_limits [[user(locn2)]];
    float4 gl_Position [[position]];
};

struct main0_in
{
    float4 a_center_k [[attribute(0)]];
    float4 a_axes [[attribute(1)]];
    float4 a_color [[attribute(2)]];
    float2 a_alpha_limits [[attribute(3)]];
};

vertex main0_out main0(main0_in in [[stage_in]], uint gl_VertexIndex [[vertex_id]])
{
    main0_out out = {};
    int i = int(gl_VertexIndex);
    float2 corner = float2(((i & 1) != 0) ? 1.0 : (-1.0), ((i & 2) != 0) ? 1.0 : (-1.0));
    float2 offset = (in.a_axes.xy * corner.x) + (in.a_axes.zw * corner.y);
    out.gl_Position = float4(in.a_center_k.xy + offset, in.a_center_k.z, 1.0);
    out.v_sigma_uv = corner * in.a_center_k.w;
    out.v_color = in.a_color;
    out.v_alpha_limits = in.a_alpha_limits;
    out.gl_Position.y = -(out.gl_Position.y);    // Invert Y-axis for Metal
    return out;
}
