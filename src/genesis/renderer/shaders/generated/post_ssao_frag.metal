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
float gsRawDepth(thread const float2& uv, thread texture2d<float> u_fg_texture, thread const sampler u_fg_textureSmplr)
{
    return u_fg_texture.sample(u_fg_textureSmplr, uv, level(0.0)).x;
}

static inline __attribute__((always_inline))
float3 gsViewPos(thread const float2& uv, thread const float& depth, constant FgParams& v_78)
{
    float _88;
    if (v_78.u_fg3.w > 0.5)
    {
        _88 = depth;
    }
    else
    {
        _88 = (depth * 2.0) - 1.0;
    }
    float ndc_z = _88;
    float4 clip = float4((uv * 2.0) - float2(1.0), ndc_z, 1.0);
    float4 view = v_78.u_fg_inv_proj * clip;
    return view.xyz / float3(fast::max(view.w, 9.9999999747524270787835121154785e-07));
}

static inline __attribute__((always_inline))
float gsHash12(thread const float2& p)
{
    float3 p3 = fract(float3(p.xyx) * 0.103100001811981201171875);
    p3 += float3(dot(p3, p3.yzx + float3(33.3300018310546875)));
    return fract((p3.x + p3.y) * p3.z);
}

static inline __attribute__((always_inline))
float gsSceneViewZ(thread const float2& uv, thread texture2d<float> u_fg_texture, thread const sampler u_fg_textureSmplr, constant FgParams& v_78)
{
    float2 param = uv;
    float d = gsRawDepth(param, u_fg_texture, u_fg_textureSmplr);
    float2 param_1 = uv;
    float param_2 = d;
    return gsViewPos(param_1, param_2, v_78).z;
}

fragment main0_out main0(main0_in in [[stage_in]], constant FgParams& v_78 [[buffer(0)]], texture2d<float> u_fg_texture [[texture(1)]], sampler u_fg_textureSmplr [[sampler(1)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float2 param = in.v_uv;
    float depth = gsRawDepth(param, u_fg_texture, u_fg_textureSmplr);
    if (depth >= 0.999989986419677734375)
    {
        out.out_color = float4(1.0);
        return out;
    }
    float2 texel = v_78.u_fg0.xy;
    float2 param_1 = in.v_uv;
    float param_2 = depth;
    float3 origin = gsViewPos(param_1, param_2, v_78);
    float2 param_3 = in.v_uv - float2(texel.x, 0.0);
    float2 param_4 = in.v_uv - float2(texel.x, 0.0);
    float param_5 = gsRawDepth(param_3, u_fg_texture, u_fg_textureSmplr);
    float3 pL = gsViewPos(param_4, param_5, v_78);
    float2 param_6 = in.v_uv + float2(texel.x, 0.0);
    float2 param_7 = in.v_uv + float2(texel.x, 0.0);
    float param_8 = gsRawDepth(param_6, u_fg_texture, u_fg_textureSmplr);
    float3 pR = gsViewPos(param_7, param_8, v_78);
    float2 param_9 = in.v_uv - float2(0.0, texel.y);
    float2 param_10 = in.v_uv - float2(0.0, texel.y);
    float param_11 = gsRawDepth(param_9, u_fg_texture, u_fg_textureSmplr);
    float3 pD = gsViewPos(param_10, param_11, v_78);
    float2 param_12 = in.v_uv + float2(0.0, texel.y);
    float2 param_13 = in.v_uv + float2(0.0, texel.y);
    float param_14 = gsRawDepth(param_12, u_fg_texture, u_fg_textureSmplr);
    float3 pU = gsViewPos(param_13, param_14, v_78);
    float3 normal = normalize(cross(pR - pL, pU - pD));
    float3 to_eye = normalize(-origin);
    if (dot(normal, to_eye) < 0.0)
    {
        normal = -normal;
    }
    float3 helper = select(float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), bool3(abs(normal.y) < 0.9900000095367431640625));
    float3 tangent = normalize(cross(helper, normal));
    float3 bitangent = cross(normal, tangent);
    float radius = fast::max(v_78.u_fg1.x, 0.001000000047497451305389404296875);
    float bias0 = v_78.u_fg1.y;
    float intensity = v_78.u_fg1.z;
    float power = fast::max(v_78.u_fg1.w, 1.0);
    float2 param_15 = floor(gl_FragCoord.xy * 0.75) + float2(17.0);
    float rotation = gsHash12(param_15) * 6.283185482025146484375;
    float occluded = 0.0;
    for (int i = 0; i < 12; i++)
    {
        float fi = float(i);
        float angle = (fi * 2.399962902069091796875) + rotation;
        float2 param_16 = float2(fi, rotation);
        float h = mix(0.1500000059604644775390625, 1.0, gsHash12(param_16));
        float3 local_dir = float3(cos(angle) * sqrt(fast::max(0.0, 1.0 - (h * h))), sin(angle) * sqrt(fast::max(0.0, 1.0 - (h * h))), h);
        float3 sample_dir = ((tangent * local_dir.x) + (bitangent * local_dir.y)) + (normal * local_dir.z);
        float scale = 0.25 + (0.75 * (fi / 12.0));
        float3 sample_pos = origin + ((sample_dir * radius) * scale);
        float4 clip = v_78.u_fg_proj * float4(sample_pos, 1.0);
        if (clip.w <= 0.0)
        {
            continue;
        }
        float3 ndc = clip.xyz / float3(clip.w);
        float2 sample_uv = (ndc.xy * 0.5) + float2(0.5);
        bool _411 = sample_uv.x < 0.0;
        bool _418;
        if (!_411)
        {
            _418 = sample_uv.x > 1.0;
        }
        else
        {
            _418 = _411;
        }
        bool _425;
        if (!_418)
        {
            _425 = sample_uv.y < 0.0;
        }
        else
        {
            _425 = _418;
        }
        bool _432;
        if (!_425)
        {
            _432 = sample_uv.y > 1.0;
        }
        else
        {
            _432 = _425;
        }
        if (_432)
        {
            continue;
        }
        float2 param_17 = sample_uv;
        float scene_z = gsSceneViewZ(param_17, u_fg_texture, u_fg_textureSmplr, v_78);
        float range_check = smoothstep(0.0, 1.0, radius / fast::max(abs(origin.z - scene_z), 9.9999997473787516355514526367188e-05));
        if (scene_z > (sample_pos.z + bias0))
        {
            occluded += range_check;
        }
    }
    float ao = 1.0 - ((occluded / 12.0) * intensity);
    ao = pow(fast::clamp(ao, 0.0, 1.0), power);
    out.out_color = float4(float3(ao), 1.0);
    return out;
}

