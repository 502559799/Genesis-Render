#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct main0_out
{
    float4 out_color [[color(0)]];
};

struct main0_in
{
    float2 v_uv [[user(locn0)]];
    float4 v_color [[user(locn1)]];
    float4 v_params [[user(locn2)]];
    float4 v_outline [[user(locn3)]];
};

fragment main0_out main0(main0_in in [[stage_in]], texture2d<float> u_batch_texture [[texture(1)]], sampler u_batch_textureSmplr [[sampler(1)]])
{
    main0_out out = {};
    float4 tex = u_batch_texture.sample(u_batch_textureSmplr, in.v_uv);
    float d = tex.x;
    float aa = fast::max(fwidth(d) * 0.75, 9.9999997473787516355514526367188e-05);
    float _43;
    if (in.v_params.w > 0.0)
    {
        _43 = in.v_params.w;
    }
    else
    {
        _43 = 1.0;
    }
    float w = _43;
    if (in.v_params.x < 0.5)
    {
        float a = tex.w * in.v_color.w;
        bool _67 = in.v_params.z > 0.0;
        bool _74;
        if (_67)
        {
            _74 = a <= in.v_params.z;
        }
        else
        {
            _74 = _67;
        }
        if (_74)
        {
            discard_fragment();
        }
        out.out_color = float4(w, (a <= 0.00999999977648258209228515625) ? w : 0.0, 1.0, 1.0);
        return out;
    }
    float fill = smoothstep(0.5 - aa, 0.5 + aa, d);
    float _100;
    if (in.v_params.y > 0.0)
    {
        _100 = mix(in.v_outline.w * smoothstep((0.5 - in.v_params.y) - aa, (0.5 - in.v_params.y) + aa, d), in.v_color.w, fill);
    }
    else
    {
        _100 = in.v_color.w * fill;
    }
    float a_1 = _100;
    if (a_1 < 0.0030000000260770320892333984375)
    {
        discard_fragment();
    }
    out.out_color = float4(w, 0.0, 1.0, 1.0);
    return out;
}
