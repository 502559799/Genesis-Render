#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct BatchParams
{
    float4x4 u_batch_view_proj;
    float4 u_batch_params;
};

struct main0_out
{
    float2 v_uv [[user(locn0)]];
    float4 v_color [[user(locn1)]];
    float4 v_params [[user(locn2)]];
    float4 v_outline [[user(locn3)]];
    float4 gl_Position [[position]];
};

struct main0_in
{
    float4 a_position_size [[attribute(0)]];
    float4 a_color [[attribute(1)]];
    float4 a_spin [[attribute(2)]];
};

vertex main0_out main0(main0_in in [[stage_in]], constant BatchParams& _83 [[buffer(0)]], uint gl_VertexIndex [[vertex_id]])
{
    main0_out out = {};
    int i = int(gl_VertexIndex);
    float2 uv = float2(float(((i == 1) || (i == 2)) || (i == 4)), float((i == 2) || (i >= 4)));
    float2 p = ((uv - float2(0.5)) * float2(1.0, -1.0)) * in.a_position_size.w;
    float c = cos(in.a_spin.x);
    float s = sin(in.a_spin.x);
    float2 offset = float2x2(float2(c, s), float2(-s, c)) * p;
    float4 clip = _83.u_batch_view_proj * float4(in.a_position_size.xyz, 1.0);
    float4 _111 = clip;
    float2 _113 = _111.xy + ((_83.u_batch_params.xy * offset.x) + (_83.u_batch_params.zw * offset.y));
    clip.x = _113.x;
    clip.y = _113.y;
    out.gl_Position = clip;
    out.v_color = in.a_color;
    out.v_uv = uv;
    out.v_params = float4(0.0);
    out.v_outline = float4(0.0);
    out.gl_Position.y = -(out.gl_Position.y);    // Invert Y-axis for Metal
    return out;
}
