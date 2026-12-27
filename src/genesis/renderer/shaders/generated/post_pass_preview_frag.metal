#pragma clang diagnostic ignored "-Wmissing-prototypes"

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

static inline __attribute__((always_inline))
float3 gsLinearToSrgb(thread const float3& c)
{
    float3 lo = c * 12.9200000762939453125;
    float3 hi = (powr(fast::max(c, float3(0.0)), float3(0.4166666567325592041015625)) * 1.05499994754791259765625) - float3(0.054999999701976776123046875);
    return select(hi, lo, c <= float3(0.003130800090730190277099609375));
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _55 [[buffer(0)]], texture2d<float> u_fg_texture [[texture(1)]], sampler u_fg_textureSmplr [[sampler(1)]])
{
    main0_out out = {};
    float _65;
    if (_55.u_fg3.y > 0.5)
    {
        _65 = 1.0 - in.v_uv.y;
    }
    else
    {
        _65 = in.v_uv.y;
    }
    float2 uv = float2(in.v_uv.x, _65);
    float4 sample_value = u_fg_texture.sample(u_fg_textureSmplr, uv, level(0.0));
    float3 c = sample_value.xyz;
    if (_55.u_fg1.x == 1.0)
    {
        float _100;
        if (_55.u_fg3.w > 0.5)
        {
            _100 = c.x;
        }
        else
        {
            _100 = (2.0 * c.x) - 1.0;
        }
        float ndc = _100;
        float4 view = _55.u_fg_inv_proj * float4((uv * 2.0) - float2(1.0), ndc, 1.0);
        c = float3(fast::clamp((((-view.z) / view.w) - _55.u_fg0.z) / fast::max(_55.u_fg0.w - _55.u_fg0.z, 9.9999997473787516355514526367188e-06), 0.0, 1.0));
    }
    else
    {
        if (_55.u_fg1.x == 2.0)
        {
            c = float3(c.x);
        }
        else
        {
            if (_55.u_fg1.x == 3.0)
            {
                c = fast::max(c * _55.u_fg2.z, float3(0.0));
                c = powr(c / (float3(1.0) + c), float3(0.4545454680919647216796875));
            }
            else
            {
                if (_55.u_fg1.x == 6.0)
                {
                    float3 _187;
                    if (_55.u_fg3.x > 0.5)
                    {
                        float3 param = c;
                        _187 = gsLinearToSrgb(param);
                    }
                    else
                    {
                        _187 = powr(fast::max(c, float3(0.0)), float3(1.0 / fast::max(_55.u_fg2.w, 0.100000001490116119384765625)));
                    }
                    c = _187;
                }
                else
                {
                    bool _208 = _55.u_fg1.x == 4.0;
                    bool _216;
                    if (!_208)
                    {
                        _216 = _55.u_fg1.x == 5.0;
                    }
                    else
                    {
                        _216 = _208;
                    }
                    if (_216)
                    {
                        if (_55.u_fg1.x == 5.0)
                        {
                            c /= (float3(1.0) + abs(c));
                        }
                        c = (float3(0.5) + (c * 0.5)) * sample_value.w;
                    }
                }
            }
        }
    }
    out.out_color = float4(c, 1.0);
    return out;
}
