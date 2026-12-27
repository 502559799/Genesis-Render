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
float3 viewPosition(thread const float2& uv, texture2d<float> u_scene_depth, sampler u_scene_depthSmplr, constant FgParams& _40)
{
    float d = u_scene_depth.sample(u_scene_depthSmplr, uv, level(0.0)).x;
    float _50;
    if (_40.u_fg3.w > 0.5)
    {
        _50 = d;
    }
    else
    {
        _50 = (2.0 * d) - 1.0;
    }
    float z = _50;
    float4 p = _40.u_fg_inv_proj * float4((uv * 2.0) - float2(1.0), z, 1.0);
    return p.xyz / float3(fast::max(p.w, 9.9999999747524270787835121154785e-07));
}

static inline __attribute__((always_inline))
float2 projectPoint(thread const float3& p, constant FgParams& _40)
{
    float4 clip = _40.u_fg_proj * float4(p, 1.0);
    return ((clip.xy / float2(fast::max(clip.w, 9.9999997473787516355514526367188e-06))) * 0.5) + float2(0.5);
}

static inline __attribute__((always_inline))
float3 surfaceAt(thread const float2& uv, texture2d<float> u_scene_depth, sampler u_scene_depthSmplr, constant FgParams& _40)
{
    float2 pixel = (floor(fast::clamp(uv, float2(0.0), float2(1.0) - _40.u_fg0.xy) / _40.u_fg0.xy) + float2(0.5)) * _40.u_fg0.xy;
    float2 param = pixel;
    return viewPosition(param, u_scene_depth, u_scene_depthSmplr, _40);
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& _40 [[buffer(0)]], texture2d<float> u_hdr_color [[texture(1)]], texture2d<float> u_scene_depth [[texture(3)]], sampler u_hdr_colorSmplr [[sampler(1)]], sampler u_scene_depthSmplr [[sampler(3)]])
{
    main0_out out = {};
    float4 src = u_hdr_color.sample(u_hdr_colorSmplr, in.v_uv, level(0.0));
    out.out_color = src;
    float2 param = in.v_uv;
    float3 p = viewPosition(param, u_scene_depth, u_scene_depthSmplr, _40);
    float3 n = fast::normalize(_40.u_fg2.xyz);
    float height = dot(n, p) + _40.u_fg2.w;
    float tolerance = fast::max(0.001000000047497451305389404296875, abs(p.z) * 0.00039999998989515006542205810546875);
    bool _174 = _40.u_fg2.w <= 0.0;
    bool _182;
    if (!_174)
    {
        _182 = abs(height) > tolerance;
    }
    else
    {
        _182 = _174;
    }
    bool _194;
    if (!_182)
    {
        _194 = (-p.z) >= (_40.u_fg0.w * 0.99989998340606689453125);
    }
    else
    {
        _194 = _182;
    }
    if (_194)
    {
        return out;
    }
    float3 _202;
    if (_40.u_fg3.x > 0.5)
    {
        _202 = float3(0.0, 0.0, -1.0);
    }
    else
    {
        _202 = fast::normalize(p);
    }
    float3 incident = _202;
    if (dot(n, incident) >= (-0.001000000047497451305389404296875))
    {
        return out;
    }
    float3 ray = reflect(incident, n);
    float reach = fast::clamp(_40.u_fg1.z, 0.00999999977648258209228515625, 500.0);
    if (ray.z > 0.0)
    {
        reach = fast::min(reach, ((-p.z) - _40.u_fg0.z) / ray.z);
    }
    float3 end = p + (ray * reach);
    float3 param_1 = end;
    float2 delta = projectPoint(param_1, _40) - in.v_uv;
    float2 room = select(in.v_uv, float2(1.0) - in.v_uv, delta > float2(0.0));
    float2 limits = room / fast::max(abs(delta), float2(9.9999999747524270787835121154785e-07));
    float span = fast::min(1.0, fast::min(limits.x, limits.y));
    float pixels = fast::max(abs(delta.x) / _40.u_fg0.x, abs(delta.y) / _40.u_fg0.y) * span;
    if (pixels < 1.0)
    {
        return out;
    }
    float steps = fast::min(ceil(pixels), fast::clamp(_40.u_fg3.y, 8.0, 96.0));
    float _316;
    if (_40.u_fg3.x > 0.5)
    {
        _316 = 1.0;
    }
    else
    {
        _316 = end.z / p.z;
    }
    float ratio = _316;
    float prev = 0.0;
    bool inFront = true;
    float thickness = fast::clamp(_40.u_fg1.w, 0.001000000047497451305389404296875, 2.0);
    for (int i = 1; i <= 96; i++)
    {
        if (float(i) > steps)
        {
            break;
        }
        float t = (float(i) * span) / steps;
        float travel = (reach * t) / mix(ratio, 1.0, t);
        float2 uv = in.v_uv + (delta * t);
        float rayZ = p.z + (travel * ray.z);
        float2 param_2 = uv;
        float3 samplePos = surfaceAt(param_2, u_scene_depth, u_scene_depthSmplr, _40);
        bool _388 = samplePos.z > rayZ;
        bool _399;
        if (_388)
        {
            _399 = (dot(n, samplePos) + _40.u_fg2.w) > tolerance;
        }
        else
        {
            _399 = _388;
        }
        bool behind = _399;
        if (behind && inFront)
        {
            float a = prev;
            float b = travel;
            for (int j = 0; j < 5; j++)
            {
                float mid = (a + b) * 0.5;
                float3 probe = p + (ray * mid);
                float3 param_3 = probe;
                float2 param_4 = projectPoint(param_3, _40);
                float3 candidate = surfaceAt(param_4, u_scene_depth, u_scene_depthSmplr, _40);
                bool _438 = candidate.z > probe.z;
                bool _449;
                if (_438)
                {
                    _449 = (dot(n, candidate) + _40.u_fg2.w) > tolerance;
                }
                else
                {
                    _449 = _438;
                }
                if (_449)
                {
                    b = mid;
                }
                else
                {
                    a = mid;
                }
            }
            float3 hit = p + (ray * b);
            float3 param_5 = hit;
            float2 hitUV = projectPoint(param_5, _40);
            float2 param_6 = hitUV;
            float3 surface = surfaceAt(param_6, u_scene_depth, u_scene_depthSmplr, _40);
            bool _478 = abs(surface.z - hit.z) > thickness;
            bool _490;
            if (!_478)
            {
                _490 = (dot(n, surface) + _40.u_fg2.w) < tolerance;
            }
            else
            {
                _490 = _478;
            }
            if (_490)
            {
                inFront = false;
                prev = travel;
                continue;
            }
            float2 edge = fast::min(hitUV, float2(1.0) - hitUV);
            float fade = smoothstep(0.0, 0.054999999701976776123046875, fast::min(edge.x, edge.y)) * (1.0 - smoothstep(0.699999988079071044921875, 1.0, b / reach));
            float fresnel = 0.449999988079071044921875 + (0.550000011920928955078125 * powr(fast::clamp(1.0 + dot(n, incident), 0.0, 1.0), 5.0));
            float3 reflected = u_hdr_color.sample(u_hdr_colorSmplr, hitUV, level(0.0)).xyz;
            float3 _545 = mix(src.xyz, reflected, float3((fast::clamp(_40.u_fg1.x, 0.0, 1.0) * fade) * fresnel));
            out.out_color.x = _545.x;
            out.out_color.y = _545.y;
            out.out_color.z = _545.z;
            break;
        }
        inFront = !behind;
        prev = travel;
    }
    return out;
}
