#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct BatchParams
{
    float4x4 u_batch_view_proj;
    float4 u_batch_params;
    float4 u_batch_cutout;
    float4 u_batch_extra;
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

vertex main0_out main0(main0_in in [[stage_in]], constant BatchParams& _74 [[buffer(0)]], uint gl_VertexIndex [[vertex_id]])
{
    main0_out out = {};
    int i = int(gl_VertexIndex);
    float2 st;
    if (i < 6)
    {
        st = float2(float(((i == 1) || (i == 2)) || (i == 4)), float((i == 2) || (i >= 4)));
    }
    else
    {
        int k = i - 6;
        int tri = k / 3;
        int corner = k - (tri * 3);
        int _60;
        if (corner == 0)
        {
            _60 = 0;
        }
        else
        {
            _60 = tri + corner;
        }
        int idx = _60;
        float ch = fast::clamp(_74.u_batch_extra.x, 0.0, 0.4799999892711639404296875);
        float hi = 1.0 - ch;
        if (idx == 0)
        {
            st = float2(ch, 0.0);
        }
        else
        {
            if (idx == 1)
            {
                st = float2(hi, 0.0);
            }
            else
            {
                if (idx == 2)
                {
                    st = float2(1.0, ch);
                }
                else
                {
                    if (idx == 3)
                    {
                        st = float2(1.0, hi);
                    }
                    else
                    {
                        if (idx == 4)
                        {
                            st = float2(hi, 1.0);
                        }
                        else
                        {
                            if (idx == 5)
                            {
                                st = float2(ch, 1.0);
                            }
                            else
                            {
                                if (idx == 6)
                                {
                                    st = float2(0.0, hi);
                                }
                                else
                                {
                                    st = float2(0.0, ch);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    float2 uv = mix(_74.u_batch_cutout.xy, _74.u_batch_cutout.zw, st);
    float2 p = ((uv - float2(0.5)) * float2(1.0, -1.0)) * in.a_position_size.w;
    float c = cos(in.a_spin.x);
    float s = sin(in.a_spin.x);
    float2 offset = float2x2(float2(c, s), float2(-s, c)) * p;
    float4 clip = _74.u_batch_view_proj * float4(in.a_position_size.xyz, 1.0);
    float4 _210 = clip;
    float2 _212 = _210.xy + ((_74.u_batch_params.xy * offset.x) + (_74.u_batch_params.zw * offset.y));
    clip.x = _212.x;
    clip.y = _212.y;
    out.gl_Position = clip;
    out.v_color = in.a_color;
    out.v_uv = uv;
    out.v_params = float4(0.0, 0.0, _74.u_batch_extra.y, _74.u_batch_extra.z);
    out.v_outline = float4(0.0);
    out.gl_Position.y = -(out.gl_Position.y);    // Invert Y-axis for Metal
    return out;
}
