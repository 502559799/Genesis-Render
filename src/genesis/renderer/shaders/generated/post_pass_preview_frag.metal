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

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _21 [[buffer(0)]], texture2d<float> u_fg_texture [[texture(1)]], sampler u_fg_textureSmplr [[sampler(1)]])
{
    main0_out out = {};
    float _32;
    if (_21.u_fg3.y > 0.5)
    {
        _32 = 1.0 - in.v_uv.y;
    }
    else
    {
        _32 = in.v_uv.y;
    }
    float2 uv = float2(in.v_uv.x, _32);
    float4 sample_value = u_fg_texture.sample(u_fg_textureSmplr, uv, level(0.0));
    float3 c = sample_value.xyz;
    if (_21.u_fg1.x == 1.0)
    {
        float _70;
        if (_21.u_fg3.w > 0.5)
        {
            _70 = c.x;
        }
        else
        {
            _70 = (2.0 * c.x) - 1.0;
        }
        float ndc = _70;
        float4 view = _21.u_fg_inv_proj * float4((uv * 2.0) - float2(1.0), ndc, 1.0);
        c = float3(fast::clamp((((-view.z) / view.w) - _21.u_fg0.z) / fast::max(_21.u_fg0.w - _21.u_fg0.z, 9.9999997473787516355514526367188e-06), 0.0, 1.0));
    }
    else
    {
        if (_21.u_fg1.x == 2.0)
        {
            c = float3(c.x);
        }
        else
        {
            if (_21.u_fg1.x == 3.0)
            {
                c = fast::max(c * _21.u_fg2.z, float3(0.0));
                c = powr(c / (float3(1.0) + c), float3(0.4545454680919647216796875));
            }
            else
            {
                bool _152 = _21.u_fg1.x == 4.0;
                bool _160;
                if (!_152)
                {
                    _160 = _21.u_fg1.x == 5.0;
                }
                else
                {
                    _160 = _152;
                }
                if (_160)
                {
                    if (_21.u_fg1.x == 5.0)
                    {
                        c /= (float3(1.0) + abs(c));
                    }
                    c = (float3(0.5) + (c * 0.5)) * sample_value.w;
                }
            }
        }
    }
    out.out_color = float4(c, 1.0);
    return out;
}

