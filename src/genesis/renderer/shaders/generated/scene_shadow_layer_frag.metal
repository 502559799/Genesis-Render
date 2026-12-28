#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct SurfaceFx
{
    float4 u_fx;
    float4 u_shape;
    float4 u_edge;
    float4 u_depth_coeff;
    float4 u_target;
};

struct main0_out
{
    float4 out_shadow_depth [[color(0)]];
};

struct main0_in
{
    float3 v_local [[user(locn0)]];
};

static inline __attribute__((always_inline))
float3 gsFxPosition(thread const float3& localPos, constant SurfaceFx& _165)
{
    return (localPos * _165.u_shape.x) + (float3(0.37000000476837158203125, -1.0, 0.2899999916553497314453125) * (_165.u_target.w * _165.u_shape.y));
}

static inline __attribute__((always_inline))
float gsFxCell(thread const int3& p)
{
    uint3 q = uint3(p);
    uint h = ((q.x * 1597334677u) ^ (q.y * 3812015801u)) ^ (q.z * 2798796415u);
    h = (h ^ (h >> 16u)) * 2246822519u;
    return float((h ^ (h >> 13u)) & 65535u) / 65535.0;
}

static inline __attribute__((always_inline))
float gsFxNoise(thread const float3& p)
{
    int3 i = int3(floor(p));
    float3 f = fract(p);
    f = (f * f) * (float3(3.0) - (f * 2.0));
    int3 param = i;
    int3 param_1 = i + int3(1, 0, 0);
    float a = mix(gsFxCell(param), gsFxCell(param_1), f.x);
    int3 param_2 = i + int3(0, 1, 0);
    int3 param_3 = i + int3(1, 1, 0);
    float b = mix(gsFxCell(param_2), gsFxCell(param_3), f.x);
    int3 param_4 = i + int3(0, 0, 1);
    int3 param_5 = i + int3(1, 0, 1);
    float c = mix(gsFxCell(param_4), gsFxCell(param_5), f.x);
    int3 param_6 = i + int3(0, 1, 1);
    int3 param_7 = i + int3(1);
    float d = mix(gsFxCell(param_6), gsFxCell(param_7), f.x);
    return mix(mix(a, b, f.y), mix(c, d, f.y), f.z);
}

static inline __attribute__((always_inline))
float gsFxEdge(thread const float& field, constant SurfaceFx& _165)
{
    float delta = field - _165.u_fx.y;
    bool _193 = delta < 0.0;
    bool _201;
    if (!_193)
    {
        _201 = _165.u_fx.y >= 1.0;
    }
    else
    {
        _201 = _193;
    }
    if (_201)
    {
        discard_fragment();
    }
    float _208;
    if (_165.u_shape.z > 0.0)
    {
        _208 = 1.0 - smoothstep(0.0, _165.u_shape.z, delta);
    }
    else
    {
        _208 = 0.0;
    }
    return _208;
}

fragment main0_out main0(main0_in in [[stage_in]], constant SurfaceFx& _165 [[buffer(0)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    if (_165.u_fx.y > 0.0)
    {
        float3 param = in.v_local;
        float3 param_1 = gsFxPosition(param, _165);
        float param_2 = gsFxNoise(param_1);
        float _233 = gsFxEdge(param_2, _165);
    }
    out.out_shadow_depth = float4(gl_FragCoord.z, 0.0, 0.0, 1.0);
    return out;
}
