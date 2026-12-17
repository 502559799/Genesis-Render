#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct Palette
{
    uint4 counts;
    float4x4 transforms[1];
};

struct Skinned
{
    float data[1];
};

struct BindPose
{
    float data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(64u, 1u, 1u);

static inline __attribute__((always_inline))
float3 unitVector(thread const float3& v)
{
    float len = length(v);
    float3 _21;
    if (len > 9.9999999747524270787835121154785e-07)
    {
        _21 = v / float3(len);
    }
    else
    {
        _21 = float3(0.0);
    }
    return _21;
}

kernel void main0(const device BindPose& src [[buffer(0)]], device Skinned& dst [[buffer(1)]], const device Palette& skin [[buffer(2)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]])
{
    uint i = gl_GlobalInvocationID.x;
    if (i >= ((device uint*)&skin.counts)[0u])
    {
        return;
    }
    uint base = i * 22u;
    for (uint k = 0u; k < 22u; k++)
    {
        dst.data[base + k] = src.data[base + k];
    }
    float4x4 pos = float4x4(float4(0.0), float4(0.0), float4(0.0), float4(0.0));
    float4x4 normal = float4x4(float4(0.0), float4(0.0), float4(0.0), float4(0.0));
    float sum = 0.0;
    for (uint k_1 = 0u; k_1 < 4u; k_1++)
    {
        float w = src.data[(base + 18u) + k_1];
        float j = round(src.data[(base + 14u) + k_1]);
        bool _127 = w > 0.0;
        bool _133;
        if (_127)
        {
            _133 = !isinf(w);
        }
        else
        {
            _133 = _127;
        }
        bool _136 = _133 && (j >= 0.0);
        bool _145;
        if (_136)
        {
            _145 = j < float(((device uint*)&skin.counts)[1u]);
        }
        else
        {
            _145 = _136;
        }
        if (!_145)
        {
            continue;
        }
        uint joint = uint(j) * 2u;
        float4x4 _160 = skin.transforms[joint] * w;
        pos = float4x4(pos[0] + _160[0], pos[1] + _160[1], pos[2] + _160[2], pos[3] + _160[3]);
        float4x4 _180 = skin.transforms[joint + 1u] * w;
        normal = float4x4(normal[0] + _180[0], normal[1] + _180[1], normal[2] + _180[2], normal[3] + _180[3]);
        sum += w;
    }
    if (sum <= 9.9999999747524270787835121154785e-07)
    {
        return;
    }
    float3 p = (pos * float4(src.data[base], src.data[base + 1u], src.data[base + 2u], 1.0)).xyz / float3(sum);
    float3 param = (float3x3(normal[0].xyz, normal[1].xyz, normal[2].xyz) * float3(src.data[base + 3u], src.data[base + 4u], src.data[base + 5u])) / float3(sum);
    float3 n = unitVector(param);
    float3 param_1 = (float3x3(normal[0].xyz, normal[1].xyz, normal[2].xyz) * float3(src.data[base + 6u], src.data[base + 7u], src.data[base + 8u])) / float3(sum);
    float3 t = unitVector(param_1);
    bool _290 = any(isnan(p));
    bool _297;
    if (!_290)
    {
        _297 = any(isinf(p));
    }
    else
    {
        _297 = _290;
    }
    bool _304;
    if (!_297)
    {
        _304 = any(isnan(n));
    }
    else
    {
        _304 = _297;
    }
    bool _311;
    if (!_304)
    {
        _311 = any(isinf(n));
    }
    else
    {
        _311 = _304;
    }
    if (_311)
    {
        return;
    }
    for (uint k_2 = 0u; k_2 < 3u; k_2++)
    {
        dst.data[base + k_2] = p[k_2];
        dst.data[(base + 3u) + k_2] = n[k_2];
        dst.data[(base + 6u) + k_2] = t[k_2];
    }
}
