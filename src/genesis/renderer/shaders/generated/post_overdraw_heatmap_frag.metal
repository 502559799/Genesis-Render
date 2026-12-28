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
float gsLuminance(thread const float3& c)
{
    return dot(c, float3(0.2125999927520751953125, 0.715200006961822509765625, 0.072200000286102294921875));
}

static inline __attribute__((always_inline))
float3 heatColor(thread const float& cost)
{
    float3 c0 = float3(0.02999999932944774627685546875, 0.100000001490116119384765625, 0.4199999868869781494140625);
    float3 c1 = float3(0.0500000007450580596923828125, 0.3400000035762786865234375, 0.980000019073486328125);
    float3 c2 = float3(0.039999999105930328369140625, 0.85000002384185791015625, 0.920000016689300537109375);
    float3 c4 = float3(0.36000001430511474609375, 0.980000019073486328125, 0.14000000059604644775390625);
    float3 c6 = float3(1.5499999523162841796875, 0.579999983310699462890625, 0.02999999932944774627685546875);
    float3 c8 = float3(2.349999904632568359375, 0.07999999821186065673828125, 0.0500000007450580596923828125);
    float3 c12 = float3(3.400000095367431640625, 0.2199999988079071044921875, 2.7999999523162841796875);
    float3 c20 = float3(5.0, 4.599999904632568359375, 5.0);
    if (cost <= 0.25)
    {
        return mix(float3(0.00999999977648258209228515625, 0.02999999932944774627685546875, 0.14000000059604644775390625), c0, float3(fast::clamp(cost / 0.25, 0.0, 1.0)));
    }
    if (cost <= 1.0)
    {
        return mix(c0, c1, float3((cost - 0.25) / 0.75));
    }
    if (cost <= 2.0)
    {
        return mix(c1, c2, float3(cost - 1.0));
    }
    if (cost <= 4.0)
    {
        return mix(c2, c4, float3((cost - 2.0) / 2.0));
    }
    if (cost <= 6.0)
    {
        return mix(c4, c6, float3((cost - 4.0) / 2.0));
    }
    if (cost <= 8.0)
    {
        return mix(c6, c8, float3((cost - 6.0) / 2.0));
    }
    if (cost <= 12.0)
    {
        return mix(c8, c12, float3((cost - 8.0) / 4.0));
    }
    return mix(c12, c20, float3(fast::clamp((cost - 12.0) / 8.0, 0.0, 1.0)));
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _182 [[buffer(0)]], texture2d<float> u_fg_texture [[texture(1)]], sampler u_fg_textureSmplr [[sampler(1)]])
{
    main0_out out = {};
    float4 src = u_fg_texture.sample(u_fg_textureSmplr, in.v_uv, level(0.0));
    if (_182.u_fg1.x < 0.5)
    {
        float3 mapped = fast::max(src.xyz, float3(0.0));
        mapped /= (float3(1.0) + mapped);
        float3 param = mapped;
        out.out_color = float4(0.0, 0.0, 0.0, gsLuminance(param));
        return out;
    }
    float3 bg = float3(fast::max(src.w, 0.0) * 0.23999999463558197021484375);
    if (src.x <= 0.00999999977648258209228515625)
    {
        out.out_color = float4(bg, 1.0);
        return out;
    }
    float param_1 = src.x;
    float3 heat = heatColor(param_1);
    out.out_color = float4(mix(bg, heat, float3(0.89999997615814208984375)), 1.0);
    return out;
}
