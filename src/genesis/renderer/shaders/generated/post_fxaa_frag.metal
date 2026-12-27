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
float luma(thread const float3& c, constant FgParams& _73)
{
    float y = fast::max(dot(c, float3(0.2989999949932098388671875, 0.58700001239776611328125, 0.114000000059604644775390625)), 0.0);
    float _146;
    if (_73.u_fg3.x > 0.5)
    {
        _146 = y;
    }
    else
    {
        _146 = sqrt(y);
    }
    return _146;
}

static inline __attribute__((always_inline))
float3 sampleColor(thread const float2& uv, texture2d<float> u_fg_texture, sampler u_fg_textureSmplr)
{
    return u_fg_texture.sample(u_fg_textureSmplr, uv, level(0.0)).xyz;
}

static inline __attribute__((always_inline))
float4 resolveEdge(thread const float2& uv, constant FgParams& _73, texture2d<float> u_fg_texture, sampler u_fg_textureSmplr)
{
    float2 t = _73.u_fg0.xy;
    float4 src = u_fg_texture.sample(u_fg_textureSmplr, uv, level(0.0));
    float3 param = src.xyz;
    float m = luma(param, _73);
    float2 param_1 = uv - t;
    float3 param_2 = sampleColor(param_1, u_fg_texture, u_fg_textureSmplr);
    float nw = luma(param_2, _73);
    float2 param_3 = uv + float2(t.x, -t.y);
    float3 param_4 = sampleColor(param_3, u_fg_texture, u_fg_textureSmplr);
    float ne = luma(param_4, _73);
    float2 param_5 = uv + float2(-t.x, t.y);
    float3 param_6 = sampleColor(param_5, u_fg_texture, u_fg_textureSmplr);
    float sw = luma(param_6, _73);
    float2 param_7 = uv + t;
    float3 param_8 = sampleColor(param_7, u_fg_texture, u_fg_textureSmplr);
    float se = luma(param_8, _73);
    float lo = fast::min(m, fast::min(fast::min(nw, ne), fast::min(sw, se)));
    float hi = fast::max(m, fast::max(fast::max(nw, ne), fast::max(sw, se)));
    if ((hi - lo) <= fast::max(fast::clamp(_73.u_fg1.z, 0.0, 1.0), hi * fast::clamp(_73.u_fg1.y, 0.0, 1.0)))
    {
        return src;
    }
    float2 d = float2(((sw + se) - nw) - ne, ((nw + sw) - ne) - se);
    float reduce = fast::max((((nw + ne) + sw) + se) * 0.03125, 0.0078125);
    d = fast::clamp(d / float2(fast::min(abs(d.x), abs(d.y)) + reduce), float2(-8.0), float2(8.0)) * t;
    float2 param_9 = uv - (d / float2(6.0));
    float2 param_10 = uv + (d / float2(6.0));
    float3 inner = (sampleColor(param_9, u_fg_texture, u_fg_textureSmplr) + sampleColor(param_10, u_fg_texture, u_fg_textureSmplr)) * 0.5;
    float2 param_11 = uv - (d * 0.5);
    float2 param_12 = uv + (d * 0.5);
    float3 outer = (inner * 0.5) + ((sampleColor(param_11, u_fg_texture, u_fg_textureSmplr) + sampleColor(param_12, u_fg_texture, u_fg_textureSmplr)) * 0.25);
    float3 param_13 = outer;
    float y = luma(param_13, _73);
    float3 resolved = select(outer, inner, bool3((y < lo) || (y > hi)));
    float4 _353 = src;
    float3 _360 = mix(_353.xyz, resolved, float3(fast::clamp(_73.u_fg1.x, 0.0, 1.0)));
    src.x = _360.x;
    src.y = _360.y;
    src.z = _360.z;
    return src;
}

static inline __attribute__((always_inline))
float3 gsSaturate(thread const float3& v)
{
    return fast::clamp(v, float3(0.0), float3(1.0));
}

static inline __attribute__((always_inline))
float3 gsLinearToSrgb(thread const float3& c)
{
    float3 lo = c * 12.9200000762939453125;
    float3 hi = (powr(fast::max(c, float3(0.0)), float3(0.4166666567325592041015625)) * 1.05499994754791259765625) - float3(0.054999999701976776123046875);
    return select(hi, lo, c <= float3(0.003130800090730190277099609375));
}

static inline __attribute__((always_inline))
float4 gsPostOutput(thread const float4& value, constant FgParams& _73)
{
    if (_73.u_fg5.x < 0.5)
    {
        return value;
    }
    float3 param = value.xyz;
    float3 c = gsSaturate(param);
    float3 _96;
    if (_73.u_fg5.x > 1.5)
    {
        float3 param_1 = c;
        _96 = gsLinearToSrgb(param_1);
    }
    else
    {
        _96 = powr(c, float3(1.0 / fast::max(0.100000001490116119384765625, _73.u_fg2.w)));
    }
    c = _96;
    float3 param_2 = c;
    return float4(gsSaturate(param_2), 1.0);
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _73 [[buffer(0)]], texture2d<float> u_fg_texture [[texture(1)]], sampler u_fg_textureSmplr [[sampler(1)]])
{
    main0_out out = {};
    float2 uv = in.v_uv;
    if (_73.u_fg3.y > 0.5)
    {
        uv.y = 1.0 - uv.y;
    }
    float2 param = uv;
    float4 param_1 = resolveEdge(param, _73, u_fg_texture, u_fg_textureSmplr);
    out.out_color = gsPostOutput(param_1, _73);
    return out;
}
