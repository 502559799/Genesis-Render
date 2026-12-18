#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wmissing-braces"
#pragma clang diagnostic ignored "-Wunused-variable"

#include <metal_stdlib>
#include <simd/simd.h>
#include <metal_atomic>

using namespace metal;

template<typename T, size_t Num>
struct spvUnsafeArray
{
    T elements[Num ? Num : 1];

    thread T& operator [] (size_t pos) thread
    {
        return elements[pos];
    }
    constexpr const thread T& operator [] (size_t pos) const thread
    {
        return elements[pos];
    }

    device T& operator [] (size_t pos) device
    {
        return elements[pos];
    }
    constexpr const device T& operator [] (size_t pos) const device
    {
        return elements[pos];
    }

    constexpr const constant T& operator [] (size_t pos) const constant
    {
        return elements[pos];
    }

    threadgroup T& operator [] (size_t pos) threadgroup
    {
        return elements[pos];
    }
    constexpr const threadgroup T& operator [] (size_t pos) const threadgroup
    {
        return elements[pos];
    }
};

struct HybridTraceParams
{
    uint4 sizes;
    float4 camera_pos;
    float4 sky_view;
    float4 sun_direction;
    float4 settings;
};

struct HybridIndirect
{
    uint count;
    uint y;
    uint z;
};

struct HybridRawOutput
{
    float4 data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(8u, 8u, 1u);

static inline __attribute__((always_inline))
uint effectMask(thread const uint& x, constant HybridTraceParams& params)
{
    bool _139 = params.settings.w > 0.5;
    bool _151;
    if (_139)
    {
        _151 = x < (params.sizes.x / 2u);
    }
    else
    {
        _151 = _139;
    }
    if (_151)
    {
        return 0u;
    }
    return uint(params.settings.z + 0.5);
}

static inline __attribute__((always_inline))
float3 sky(thread const float& direction_y)
{
    float3 horizon = float3(0.4099999964237213134765625, 0.4799999892711639404296875, 0.550000011920928955078125);
    return mix(horizon, float3(0.054999999701976776123046875, 0.12999999523162841796875, 0.2800000011920928955078125), float3(smoothstep(-0.119999997317790985107421875, 0.60000002384185791015625, direction_y)));
}

static inline __attribute__((always_inline))
float3 skyPixel(thread const uint2& p, constant HybridTraceParams& params)
{
    float2 uv = (float2(p) + float2(0.5)) / float2(params.sizes.xy);
    float2 ray_xy = ((uv * 2.0) - float2(1.0)) * params.sky_view.zw;
    float ray_y = (params.sky_view.x + (params.sky_view.y * ray_xy.y)) * rsqrt(1.0 + dot(ray_xy, ray_xy));
    float param = ray_y;
    return sky(param);
}

static inline __attribute__((always_inline))
float3 directLight(thread const float3& view, thread const float3& n, thread const float3& albedo, thread const float& metallic, thread const float& roughness, thread const float& shadow, constant HybridTraceParams& params)
{
    float3 sun = fast::normalize(params.sun_direction.xyz);
    float ndl = fast::max(dot(n, sun), 0.0);
    float ndh = fast::max(dot(n, fast::normalize(sun + view)), 0.0);
    float gloss = mix(180.0, 7.0, roughness * roughness);
    float3 f0 = mix(float3(0.04500000178813934326171875), albedo, float3(metallic));
    float3 spec = (f0 * powr(ndh, gloss)) * mix(1.60000002384185791015625, 0.3499999940395355224609375, roughness);
    return ((albedo * (float3(0.104999996721744537353515625, 0.14000000059604644775390625, 0.20000000298023223876953125) + ((float3(1.0, 0.930000007152557373046875, 0.790000021457672119140625) * ndl) * shadow))) * (1.0 - (0.64999997615814208984375 * metallic))) + ((float3(1.0, 0.930000007152557373046875, 0.790000021457672119140625) * spec) * shadow);
}

kernel void main0(constant HybridTraceParams& params [[buffer(0)]], device HybridIndirect& args [[buffer(1)]], device HybridRawOutput& raw_output [[buffer(5)]], texture2d<float> u_gbuffer_position [[texture(6)]], texture2d<float> u_gbuffer_normal [[texture(7)]], texture2d<float> u_gbuffer_albedo [[texture(8)]], texture2d<float> u_gbuffer_material [[texture(9)]], sampler u_gbuffer_positionSmplr [[sampler(6)]], sampler u_gbuffer_normalSmplr [[sampler(7)]], sampler u_gbuffer_albedoSmplr [[sampler(8)]], sampler u_gbuffer_materialSmplr [[sampler(9)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]], uint gl_LocalInvocationIndex [[thread_index_in_threadgroup]], uint3 gl_WorkGroupID [[threadgroup_position_in_grid]])
{
    threadgroup spvUnsafeArray<uint, 64> pending;
    uint2 p = gl_GlobalInvocationID.xy;
    uint lane = gl_LocalInvocationIndex;
    bool inside = all(p < params.sizes.xy);
    int2 pixel = int2(p);
    float4 albedo = float4(0.0);
    float4 material = float4(0.0);
    uint param = p.x;
    uint mask = effectMask(param, params);
    if (inside)
    {
        albedo = u_gbuffer_albedo.read(uint2(pixel), 0);
        bool _252 = albedo.w >= 0.5;
        bool _258;
        if (_252)
        {
            _258 = (mask & 3u) == 0u;
        }
        else
        {
            _258 = _252;
        }
        if (_258)
        {
            material = u_gbuffer_material.read(uint2(pixel), 0);
        }
    }
    bool _269 = albedo.w >= 0.5;
    bool _304;
    if (_269)
    {
        bool _274 = (mask & 3u) != 0u;
        bool _289;
        if (!_274)
        {
            bool _281 = (mask & 4u) != 0u;
            bool _288;
            if (_281)
            {
                _288 = material.x > 0.0500000007450580596923828125;
            }
            else
            {
                _288 = _281;
            }
            _289 = _288;
        }
        else
        {
            _289 = _274;
        }
        bool _303;
        if (!_289)
        {
            bool _296 = (mask & 8u) != 0u;
            bool _302;
            if (_296)
            {
                _302 = material.x < 1.0;
            }
            else
            {
                _302 = _296;
            }
            _303 = _302;
        }
        else
        {
            _303 = _289;
        }
        _304 = _303;
    }
    else
    {
        _304 = _269;
    }
    bool trace = _304;
    pending[lane] = uint(trace);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lane == 0u)
    {
        uint anyRay = pending[0];
        for (uint i = 1u; (i < 64u) && (anyRay == 0u); i++)
        {
            anyRay = pending[i];
        }
        pending[0] = anyRay;
        if (anyRay != 0u)
        {
            uint _351 = atomic_fetch_add_explicit((device atomic_uint*)&args.count, 1u, memory_order_relaxed);
            uint slot = _351;
            raw_output.data[(params.sizes.x * params.sizes.y) + slot] = float4(float2(gl_WorkGroupID.xy * uint2(8u)), 0.0, 0.0);
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    bool _375 = !inside;
    bool _382;
    if (!_375)
    {
        _382 = pending[0] != 0u;
    }
    else
    {
        _382 = _375;
    }
    if (_382)
    {
        return;
    }
    float3 color;
    if (albedo.w < 0.5)
    {
        uint2 param_1 = p;
        color = skyPixel(param_1, params);
    }
    else
    {
        float3 pos = u_gbuffer_position.read(uint2(pixel), 0).xyz;
        float3 n = fast::normalize(u_gbuffer_normal.read(uint2(pixel), 0).xyz);
        float3 param_2 = fast::normalize(params.camera_pos.xyz - pos);
        float3 param_3 = n;
        float3 param_4 = albedo.xyz;
        float param_5 = material.x;
        float param_6 = material.y;
        float param_7 = 1.0;
        color = directLight(param_2, param_3, param_4, param_5, param_6, param_7, params);
    }
    if (params.camera_pos.w > 2.5)
    {
        color = (color * 0.300000011920928955078125) + float3(0.014999999664723873138427734375, 0.04500000178813934326171875, 0.10999999940395355224609375);
    }
    raw_output.data[(p.y * params.sizes.x) + p.x] = float4(color, 1.0);
}
