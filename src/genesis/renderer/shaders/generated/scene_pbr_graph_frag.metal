#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wmissing-braces"

#include <metal_stdlib>
#include <simd/simd.h>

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

struct PbrSurface
{
    float3 N;
    float3 V;
    float3 albedo;
    float metallic;
    float roughness;
    float ao;
    float3 F0;
    float3 emissive;
    int shading_mode;
};

struct Material
{
    float4 u_base_color_factor;
    float4 u_emissive_factor;
    float4 u_material_params0;
    float4 u_material_params1;
    float4 u_texture_mask;
    float4 u_material_extra;
    float4 u_uv_transform;
    float4 u_material_color2;
    float4 u_sheen;
    float4 u_attenuation;
    float4 u_map_params;
    float4 u_graph_outputs;
    float4 u_graph_code[24];
};

struct PerFrame
{
    float4x4 u_view;
    float4x4 u_projection;
    float4x4 u_view_projection;
    float4x4 u_inv_view_projection;
    float4x4 u_inv_view;
    float4 u_camera_position;
    float4 u_frame_params;
    float4 u_viewport_params;
    float4 u_backend_params;
};

struct Environment
{
    float4 u_env_params;
    float4 u_ibl_params;
    float4 u_sky_tint;
    float4 u_ground_tint;
};

struct GpuLight
{
    float4 position_range;
    float4 direction_cone;
    float4 color_intensity;
    float4 type_params;
};

struct Lights
{
    GpuLight u_lights[128];
    float4 u_light_count_params;
    float4 u_ambient_color;
    float4x4 u_shadow_matrices[4];
    float4 u_shadow_splits;
    float4 u_shadow_cascade_scales;
    float4 u_shadow_params;
    float4 u_shadow_options;
    float4 u_fp_grid_params;
};

struct GpuLight_1
{
    float4 position_range;
    float4 direction_cone;
    float4 color_intensity;
    float4 type_params;
};

struct PerDraw
{
    float4x4 u_model;
    float4x4 u_normal_matrix;
    float4 u_object_params;
};

struct main0_out
{
    float4 out_color [[color(0)]];
};

struct main0_in
{
    float3 v_world_position [[user(locn0)]];
    float3 v_normal [[user(locn1)]];
    float4 v_tangent [[user(locn2)]];
    float2 v_uv0 [[user(locn3)]];
    float2 v_uv1 [[user(locn4)]];
};

static inline __attribute__((always_inline))
void gsApplyGraph(thread const float3& N, thread const float3& V, thread float3& base, thread float3& emission, thread float& roughness, thread float& metallic, constant Material& _865, thread float2& v_uv0, constant PerFrame& _1031, thread float3& v_world_position)
{
    spvUnsafeArray<float3, 25> r;
    r[0] = float3(0.0);
    float3 previous = float3(0.0);
    float3 _893;
    float3 _910;
    for (int i = 0; i < 24; i++)
    {
        float4 word = _865.u_graph_code[i];
        int op = int(word.x);
        if (op == 0)
        {
            break;
        }
        float3 value = word.yzw;
        if (op >= 12)
        {
            if (int(word.y) == i)
            {
                _893 = previous;
            }
            else
            {
                _893 = r[int(word.y)];
            }
            float3 a = _893;
            if (int(word.z) == i)
            {
                _910 = previous;
            }
            else
            {
                _910 = r[int(word.z)];
            }
            float3 b = _910;
            switch (op)
            {
                case 12:
                {
                    value = a + b;
                    break;
                }
                case 13:
                {
                    value = a - b;
                    break;
                }
                case 14:
                {
                    value = a * b;
                    break;
                }
                case 15:
                {
                    value = (a * sign(b)) / fast::max(abs(b), float3(9.9999997473787516355514526367188e-06));
                    break;
                }
                case 16:
                {
                    value = mix(a, b, r[int(word.w)]);
                    break;
                }
                case 17:
                {
                    value = sin(a);
                    break;
                }
                case 18:
                {
                    value = abs(a);
                    break;
                }
                case 19:
                {
                    value = fract(a);
                    break;
                }
                case 20:
                {
                    value = fast::clamp(a, float3(0.0), float3(1.0));
                    break;
                }
                case 21:
                {
                    value = float3(dot(a, b));
                    break;
                }
                case 22:
                {
                    value = step(a, b);
                    break;
                }
                case 23:
                {
                    value = a.xxx;
                    break;
                }
                case 24:
                {
                    value = a.yyy;
                    break;
                }
                case 25:
                {
                    value = a.zzz;
                    break;
                }
            }
        }
        else
        {
            switch (op)
            {
                case 2:
                {
                    value = base;
                    break;
                }
                case 3:
                {
                    value = emission;
                    break;
                }
                case 4:
                {
                    value = float3(v_uv0.x);
                    break;
                }
                case 5:
                {
                    value = float3(v_uv0.y);
                    break;
                }
                case 6:
                {
                    value = float3(_1031.u_frame_params.x);
                    break;
                }
                case 7:
                {
                    value = float3(1.0 - fast::clamp(dot(N, V), 0.0, 1.0));
                    break;
                }
                case 8:
                {
                    value = N;
                    break;
                }
                case 9:
                {
                    value = v_world_position;
                    break;
                }
                case 10:
                {
                    value = float3(roughness);
                    break;
                }
                case 11:
                {
                    value = float3(metallic);
                    break;
                }
            }
        }
        previous = fast::clamp(value, float3(-65504.0), float3(65504.0));
        r[i + 1] = previous;
    }
    int4 dst = int4(_865.u_graph_outputs);
    if (dst.x < 0)
    {
        base = float3(0.0);
    }
    else
    {
        if (dst.x > 0)
        {
            base = fast::clamp(r[dst.x], float3(0.0), float3(1.0));
        }
    }
    if (dst.y > 0)
    {
        emission = fast::max(r[dst.y], float3(0.0));
    }
    if (dst.z > 0)
    {
        roughness = fast::clamp(r[dst.z].x, 0.0, 1.0);
    }
    if (dst.w > 0)
    {
        metallic = fast::clamp(r[dst.w].x, 0.0, 1.0);
    }
}

static inline __attribute__((always_inline))
float gsSaturate(thread const float& v)
{
    return fast::clamp(v, 0.0, 1.0);
}

static inline __attribute__((always_inline))
PbrSurface gsMakeSurface(thread const float3& N, thread const float3& V, thread const float3& albedo, thread const float& metallic, thread const float& roughness, thread const float& ao, thread const float3& emissive, thread const int& shading_mode)
{
    PbrSurface s;
    s.N = fast::normalize(N);
    s.V = fast::normalize(V);
    s.albedo = albedo;
    float param = metallic;
    s.metallic = gsSaturate(param);
    float param_1 = roughness;
    s.roughness = fast::max(gsSaturate(param_1), 0.04500000178813934326171875);
    float param_2 = ao;
    s.ao = gsSaturate(param_2);
    s.emissive = emissive;
    s.shading_mode = shading_mode;
    s.F0 = mix(float3(0.039999999105930328369140625), albedo, float3(s.metallic));
    return s;
}

static inline __attribute__((always_inline))
float3 gsTangent(thread const float3& N, thread const float4& tangent, thread const float& angle)
{
    float3 t = tangent.xyz - (N * dot(tangent.xyz, N));
    if (!(dot(t, t) > 9.9999999747524270787835121154785e-07))
    {
        t = cross(select(float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), bool3(abs(N.y) < 0.9900000095367431640625)), N);
    }
    t = fast::normalize(t);
    float3 b = cross(N, t) * ((tangent.w < 0.0) ? (-1.0) : 1.0);
    return (t * cos(angle)) + (b * sin(angle));
}

static inline __attribute__((always_inline))
void gsGatherPhysical(thread const float3& N, thread const float3& V, constant Material& _865, thread float2& v_uv0, thread float4& gsExt, thread float4& gsOptical, thread float4& gsSheen, thread float3& gsCoatN, texture2d<float> u_surface_map, sampler u_surface_mapSmplr, thread float2& v_uv1, texture2d<float> u_sheen_map, sampler u_sheen_mapSmplr, thread float3& v_normal, thread float4& v_tangent, texture2d<float> u_coat_normal, sampler u_coat_normalSmplr, texture2d<float> u_anisotropy_map, sampler u_anisotropy_mapSmplr)
{
    int flags = int(_865.u_map_params.x);
    int uv = int(_865.u_map_params.y);
    gsExt = _865.u_material_extra;
    gsOptical = _865.u_material_color2;
    gsSheen = _865.u_sheen;
    gsCoatN = N;
    if ((flags & 1) != 0)
    {
        float4 mask = u_surface_map.sample(u_surface_mapSmplr, select(v_uv0, v_uv1, bool2((uv & 15) == 15)));
        bool _1262 = (uv & 15) != 0;
        bool _1268;
        if (_1262)
        {
            _1268 = (uv & 15) != 15;
        }
        else
        {
            _1268 = _1262;
        }
        if (_1268)
        {
            float4 other = u_surface_map.sample(u_surface_mapSmplr, v_uv1);
            mask = select(mask, other, (int4(uv) & int4(1, 2, 4, 8)) != int4(0));
        }
        float4 _1287 = gsExt;
        float3 _1289 = _1287.yzw * mask.xyz;
        gsExt.y = _1289.x;
        gsExt.z = _1289.y;
        gsExt.w = _1289.z;
        gsOptical.w *= mask.w;
    }
    if ((flags & 2) != 0)
    {
        float4 mask_1 = u_sheen_map.sample(u_sheen_mapSmplr, select(v_uv0, v_uv1, bool2((uv & 16) != 0)));
        if (((uv >> 4) & 1) != ((uv >> 5) & 1))
        {
            mask_1.w = u_sheen_map.sample(u_sheen_mapSmplr, select(v_uv0, v_uv1, bool2((uv & 32) != 0))).w;
        }
        gsSheen *= mask_1;
    }
    if ((flags & 4) != 0)
    {
        float3 n = fast::normalize(v_normal);
        float3 param = n;
        float4 param_1 = v_tangent;
        float param_2 = 0.0;
        float3 t = gsTangent(param, param_1, param_2);
        float3 b = cross(n, t) * v_tangent.w;
        float3 map = (u_coat_normal.sample(u_coat_normalSmplr, select(v_uv0, v_uv1, bool2((uv & 64) != 0))).xyz * 2.0) - float3(1.0);
        float3 _1387 = map;
        float2 _1389 = _1387.xy * _865.u_map_params.z;
        map.x = _1389.x;
        map.y = _1389.y;
        gsCoatN = fast::normalize(float3x3(float3(t), float3(b), float3(n)) * map);
        bool _1416 = _865.u_material_params1.z > 0.5;
        bool _1423;
        if (_1416)
        {
            _1423 = dot(gsCoatN, V) < 0.0;
        }
        else
        {
            _1423 = _1416;
        }
        if (_1423)
        {
            gsCoatN = -gsCoatN;
        }
    }
    if ((flags & 8) != 0)
    {
        float3 map_1 = u_anisotropy_map.sample(u_anisotropy_mapSmplr, select(v_uv0, v_uv1, bool2((uv & 128) != 0))).xyz;
        float2 direction = (map_1.xy * 2.0) - float2(1.0);
        gsOptical.y *= map_1.z;
        if (dot(direction, direction) > 9.9999997473787516355514526367188e-05)
        {
            gsOptical.z += precise::atan2(direction.y, direction.x);
        }
    }
}

static inline __attribute__((always_inline))
float gsShadowSplit(thread const int& c, constant Lights& _1993)
{
    if (c == 0)
    {
        return _1993.u_shadow_splits.x;
    }
    if (c == 1)
    {
        return _1993.u_shadow_splits.y;
    }
    if (c == 2)
    {
        return _1993.u_shadow_splits.z;
    }
    return _1993.u_shadow_splits.w;
}

static inline __attribute__((always_inline))
float gsShadowScale(thread const int& c, constant Lights& _1993)
{
    if (c == 0)
    {
        return _1993.u_shadow_cascade_scales.x;
    }
    if (c == 1)
    {
        return _1993.u_shadow_cascade_scales.y;
    }
    if (c == 2)
    {
        return _1993.u_shadow_cascade_scales.z;
    }
    return _1993.u_shadow_cascade_scales.w;
}

static inline __attribute__((always_inline))
float4x4 gsShadowMatrix(thread const int& c, constant Lights& _1993)
{
    if (c == 0)
    {
        return _1993.u_shadow_matrices[0];
    }
    if (c == 1)
    {
        return _1993.u_shadow_matrices[1];
    }
    if (c == 2)
    {
        return _1993.u_shadow_matrices[2];
    }
    return _1993.u_shadow_matrices[3];
}

static inline __attribute__((always_inline))
float gsSampleCascadeShadow(thread const int& c, thread const int& cascade_count, thread const float3& world_pos, thread const float3& N, thread const float3& L, constant PerFrame& _1031, thread float4& gl_FragCoord, constant Lights& _1993, texture2d<float> u_shadow_map, sampler u_shadow_mapSmplr)
{
    int param = c;
    float scale = fast::max(gsShadowScale(param, _1993), 1.0);
    float NoL = fast::clamp(dot(N, L), 0.0, 1.0);
    float normal_bias = (_1993.u_shadow_params.w * scale) * (1.0 - (0.449999988079071044921875 * NoL));
    float slope_bias = (_1993.u_shadow_params.z * mix(2.5, 1.0, NoL)) * sqrt(scale);
    float3 biased_pos = world_pos + (N * normal_bias);
    int param_1 = c;
    float4 lp = gsShadowMatrix(param_1, _1993) * float4(biased_pos, 1.0);
    if (abs(lp.w) < 9.9999999747524270787835121154785e-07)
    {
        return 1.0;
    }
    float3 proj = lp.xyz / float3(lp.w);
    float _2129;
    if (_1031.u_backend_params.y > 0.5)
    {
        _2129 = proj.z;
    }
    else
    {
        _2129 = (proj.z * 0.5) + 0.5;
    }
    float current_depth = _2129;
    float2 tile_uv = (proj.xy * 0.5) + float2(0.5);
    bool _2148 = tile_uv.x <= 0.0;
    bool _2155;
    if (!_2148)
    {
        _2155 = tile_uv.x >= 1.0;
    }
    else
    {
        _2155 = _2148;
    }
    bool _2162;
    if (!_2155)
    {
        _2162 = tile_uv.y <= 0.0;
    }
    else
    {
        _2162 = _2155;
    }
    bool _2169;
    if (!_2162)
    {
        _2169 = tile_uv.y >= 1.0;
    }
    else
    {
        _2169 = _2162;
    }
    if ((_2169 || (current_depth <= 0.0)) || (current_depth >= 1.0))
    {
        return 1.0;
    }
    float2 tile_origin = float2(0.0);
    float tile_scale = 1.0;
    if (cascade_count > 1)
    {
        float col = float((c == 1) || (c == 3));
        float row = float(c >= 2);
        tile_origin = float2(col, row) * 0.5;
        tile_scale = 0.5;
    }
    float atlas_texel = _1993.u_shadow_params.y;
    float2 atlas_uv = tile_origin + (tile_uv * tile_scale);
    float2 uv_min = tile_origin + float2(atlas_texel * 1.5);
    float2 uv_max = (tile_origin + float2(tile_scale)) - float2(atlas_texel * 1.5);
    float ign = fract(52.98291778564453125 * fract(dot(gl_FragCoord.xy, float2(0.067110560834407806396484375, 0.005837149918079376220703125))));
    float angle0 = ign * 6.283185482025146484375;
    float radius = fast::max(_1993.u_shadow_options.x, 0.0) * atlas_texel;
    float lit_sum = 0.0;
    for (int tap = 0; tap < 16; tap++)
    {
        float r = sqrt((float(tap) + 0.5) / 16.0);
        float theta = (float(tap) * 2.3999631404876708984375) + angle0;
        float2 offset = float2(cos(theta), sin(theta)) * (r * radius);
        float2 sample_uv = fast::clamp(atlas_uv + offset, uv_min, uv_max);
        float map_depth = u_shadow_map.sample(u_shadow_mapSmplr, sample_uv, level(0.0)).x;
        lit_sum += float((current_depth - slope_bias) <= map_depth);
    }
    return lit_sum * 0.0625;
}

static inline __attribute__((always_inline))
float gsShadowFactor(thread const float3& world_pos, thread const float3& N, thread const float3& L, thread int& out_cascade, constant PerFrame& _1031, thread float4& gl_FragCoord, constant Lights& _1993, texture2d<float> u_shadow_map, sampler u_shadow_mapSmplr)
{
    out_cascade = -1;
    if (_1993.u_shadow_params.x < 0.5)
    {
        return 1.0;
    }
    int cascade_count = clamp(int(_1993.u_shadow_options.z + 0.5), 1, 4);
    float view_z = -(_1031.u_view * float4(world_pos, 1.0)).z;
    int param = cascade_count - 1;
    float max_dist = gsShadowSplit(param, _1993);
    if ((view_z <= 0.0) || (view_z > max_dist))
    {
        return 1.0;
    }
    int c = cascade_count - 1;
    if (view_z <= _1993.u_shadow_splits.x)
    {
        c = 0;
    }
    else
    {
        bool _2354 = cascade_count > 1;
        bool _2361;
        if (_2354)
        {
            _2361 = view_z <= _1993.u_shadow_splits.y;
        }
        else
        {
            _2361 = _2354;
        }
        if (_2361)
        {
            c = 1;
        }
        else
        {
            bool _2366 = cascade_count > 2;
            bool _2373;
            if (_2366)
            {
                _2373 = view_z <= _1993.u_shadow_splits.z;
            }
            else
            {
                _2373 = _2366;
            }
            if (_2373)
            {
                c = 2;
            }
        }
    }
    out_cascade = c;
    int param_1 = c;
    int param_2 = cascade_count;
    float3 param_3 = world_pos;
    float3 param_4 = N;
    float3 param_5 = L;
    float shadow = gsSampleCascadeShadow(param_1, param_2, param_3, param_4, param_5, _1031, gl_FragCoord, _1993, u_shadow_map, u_shadow_mapSmplr);
    if ((c + 1) < cascade_count)
    {
        int param_6 = c;
        float split_far = gsShadowSplit(param_6, _1993);
        float _2402;
        if (c == 0)
        {
            _2402 = 0.0;
        }
        else
        {
            int param_7 = c - 1;
            _2402 = gsShadowSplit(param_7, _1993);
        }
        float split_near = _2402;
        float blend_band = fast::max((split_far - split_near) * 0.119999997317790985107421875, 0.25);
        if (view_z > (split_far - blend_band))
        {
            float t = fast::clamp((view_z - (split_far - blend_band)) / blend_band, 0.0, 1.0);
            int param_8 = c + 1;
            int param_9 = cascade_count;
            float3 param_10 = world_pos;
            float3 param_11 = N;
            float3 param_12 = L;
            float next_shadow = gsSampleCascadeShadow(param_8, param_9, param_10, param_11, param_12, _1031, gl_FragCoord, _1993, u_shadow_map, u_shadow_mapSmplr);
            shadow = mix(shadow, next_shadow, t);
        }
    }
    float dist_fade = 1.0 - smoothstep(max_dist * 0.87999999523162841796875, max_dist, view_z);
    float strength = fast::clamp(_1993.u_shadow_options.y, 0.0, 1.0);
    return mix(1.0, mix(1.0, shadow, strength), dist_fade);
}

static inline __attribute__((always_inline))
float3 gsFresnelSchlick(thread const float& cosTheta, thread const float3& F0)
{
    float f = powr(fast::clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
    return F0 + ((float3(1.0) - F0) * f);
}

static inline __attribute__((always_inline))
float gsAnisotropicDV(thread const PbrSurface& s, thread const float3& L, thread const float3& H, thread const float& nl, thread const float& nv, thread const float& nh, thread const float& strength, thread float3& gsBrushT)
{
    float3 B = cross(s.N, gsBrushT);
    float a = s.roughness * s.roughness;
    float2 axes = float2(mix(a, 1.0, strength * strength), a);
    float2 h = float2(dot(H, gsBrushT), dot(H, B)) / axes;
    float norm = dot(h, h) + (nh * nh);
    float D = 1.0 / fast::max((((3.1415927410125732421875 * axes.x) * axes.y) * norm) * norm, 9.9999999392252902907785028219223e-09);
    float2 v = axes * float2(dot(s.V, gsBrushT), dot(s.V, B));
    float2 l = axes * float2(dot(L, gsBrushT), dot(L, B));
    return (D * 0.5) / fast::max((nl * length(float3(v, nv))) + (nv * length(float3(l, nl))), 9.9999997473787516355514526367188e-06);
}

static inline __attribute__((always_inline))
float gsDistributionBlinnPhong(thread const float& NoH, thread const float& roughness)
{
    float a = fast::max(roughness * roughness, 9.9999997473787516355514526367188e-05);
    float shininess = fast::max((2.0 / (a * a)) - 2.0, 1.0);
    float norm = (shininess + 2.0) / 6.283185482025146484375;
    return norm * powr(fast::max(NoH, 0.0), shininess);
}

static inline __attribute__((always_inline))
float gsDistributionGGX(thread const float& NoH, thread const float& roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float d = (((NoH * a2) - NoH) * NoH) + 1.0;
    return a2 / fast::max((3.1415927410125732421875 * d) * d, 1.0000000116860974230803549289703e-07);
}

static inline __attribute__((always_inline))
float gsDistribution(thread const float& NoH, thread const float& roughness, thread const int& shading_mode)
{
    if (shading_mode == 1)
    {
        float param = NoH;
        float param_1 = roughness;
        return gsDistributionBlinnPhong(param, param_1);
    }
    float param_2 = NoH;
    float param_3 = roughness;
    return gsDistributionGGX(param_2, param_3);
}

static inline __attribute__((always_inline))
float gsGeometrySchlickGGX(thread const float& NoV, thread const float& roughness)
{
    float k = ((roughness + 1.0) * (roughness + 1.0)) / 8.0;
    return NoV / ((NoV * (1.0 - k)) + k);
}

static inline __attribute__((always_inline))
float gsGeometrySmith(thread const float& NoV, thread const float& NoL, thread const float& roughness)
{
    float param = NoV;
    float param_1 = roughness;
    float param_2 = NoL;
    float param_3 = roughness;
    return gsGeometrySchlickGGX(param, param_1) * gsGeometrySchlickGGX(param_2, param_3);
}

static inline __attribute__((always_inline))
float gsDistributionCharlie(thread const float& NoH, thread const float& sheen_roughness)
{
    float r = fast::clamp(sheen_roughness, 0.039999999105930328369140625, 1.0);
    float inv_alpha = 1.0 / (r * r);
    float sinH = sqrt(fast::max(1.0 - (NoH * NoH), 0.0));
    float norm = (2.0 + inv_alpha) / 6.283185482025146484375;
    return norm * powr(fast::max(sinH, 0.0), inv_alpha);
}

static inline __attribute__((always_inline))
float3 gsEvaluateDirectLight(thread const PbrSurface& s, thread const float3& L, thread const float3& radiance, thread const float4& ext, thread const float4& lobe_color)
{
    float3 Lv = fast::normalize(L);
    float3 H = fast::normalize(s.V + Lv);
    float NoV = fast::max(dot(s.N, s.V), 9.9999997473787516355514526367188e-06);
    float NoL = fast::max(dot(s.N, Lv), 0.0);
    float NoH = fast::max(dot(s.N, H), 0.0);
    float VoH = fast::max(dot(s.V, H), 0.0);
    int model = s.shading_mode;
    float sss_amount = fast::clamp(ext.y, 0.0, 1.0);
    float sheen_amount = fast::clamp(ext.z, 0.0, 1.0);
    float sheen_rough = fast::clamp(ext.w, 0.039999999105930328369140625, 1.0);
    float param = NoH;
    float param_1 = s.roughness;
    int param_2 = model;
    float D = gsDistribution(param, param_1, param_2);
    float param_3 = NoV;
    float param_4 = fast::max(NoL, 9.9999997473787516355514526367188e-05);
    float param_5 = s.roughness;
    float G = gsGeometrySmith(param_3, param_4, param_5);
    float param_6 = VoH;
    float3 param_7 = s.F0;
    float3 F = gsFresnelSchlick(param_6, param_7);
    float3 specular = (F * (D * G)) / float3(fast::max((4.0 * NoV) * fast::max(NoL, 9.9999997473787516355514526367188e-05), 9.9999997473787516355514526367188e-05));
    float3 kS = F;
    float3 kD = (float3(1.0) - kS) * (1.0 - s.metallic);
    float3 diffuse_lambert = (kD * s.albedo) / float3(3.1415927410125732421875);
    if (model == 3)
    {
        float wrap_width = mix(0.07999999821186065673828125, 0.85000002384185791015625, sss_amount);
        float wrapped_NoL = fast::clamp((NoL + wrap_width) / (1.0 + wrap_width), 0.0, 1.0);
        float3 wrapped_diffuse = ((kD * s.albedo) / float3(3.1415927410125732421875)) * wrapped_NoL;
        float through = powr(fast::clamp(dot(s.V, -Lv), 0.0, 1.0), 3.0);
        float thickness = fast::clamp(lobe_color.w, 0.0500000007450580596923828125, 4.0);
        float3 back_scatter = ((lobe_color.xyz * through) * sss_amount) / float3(thickness);
        float3 result = ((specular * fast::max(NoL, 0.0)) + wrapped_diffuse) + back_scatter;
        return result * radiance;
    }
    if (model == 4)
    {
        float wrapped_NoL_1 = fast::clamp((NoL + 0.5) / 1.5, 0.0, 1.0);
        float3 cloth_diffuse = ((kD * s.albedo) / float3(3.1415927410125732421875)) * wrapped_NoL_1;
        float param_8 = NoH;
        float param_9 = sheen_rough;
        float Dc = gsDistributionCharlie(param_8, param_9);
        float3 Fsheen = lobe_color.xyz * (0.25 + (0.75 * powr(fast::clamp(1.0 - NoH, 0.0, 1.0), 5.0)));
        float3 sheen = ((Fsheen * Dc) * sheen_amount) / float3(fast::max((4.0 * NoV) + 0.5, 1.0));
        float3 cloth_spec = specular * mix(1.0, 0.3499999940395355224609375, 1.0 - s.metallic);
        return ((cloth_diffuse + (cloth_spec * NoL)) + (sheen * fast::max(NoL, 0.0))) * radiance;
    }
    if (NoL <= 0.0)
    {
        return float3(0.0);
    }
    return ((diffuse_lambert + specular) * radiance) * NoL;
}

static inline __attribute__((always_inline))
float3 gsLayeredLight(thread const PbrSurface& s, thread const float3& L, thread const float3& radiance, thread float4& ext, thread float4& optical, thread float3& gsBrushT, thread float4& gsExt, thread float4& gsOptical, thread float4& gsSheen, thread float3& gsCoatN)
{
    bool _1573 = optical.x == 1.0;
    bool _1579;
    if (_1573)
    {
        _1579 = s.metallic == 0.0;
    }
    else
    {
        _1579 = _1573;
    }
    bool matched = _1579;
    ext = gsExt;
    optical = gsOptical;
    float nl = dot(s.N, L);
    if (nl <= 0.0)
    {
        return float3(0.0);
    }
    float nv = fast::max(dot(s.N, s.V), 9.9999997473787516355514526367188e-06);
    float3 H = fast::normalize(s.V + L);
    float nh = fast::max(dot(s.N, H), 0.0);
    float vh = fast::max(dot(s.V, H), 0.0);
    float3 base;
    if (matched)
    {
        base = (s.albedo * radiance) * (nl / 3.1415927410125732421875);
    }
    else
    {
        if (optical.y > 0.0)
        {
            float param = vh;
            float3 param_1 = s.F0;
            float3 F = gsFresnelSchlick(param, param_1);
            float3 diffuse = (((float3(1.0) - F) * (1.0 - s.metallic)) * s.albedo) / float3(3.1415927410125732421875);
            PbrSurface param_2 = s;
            float3 param_3 = L;
            float3 param_4 = H;
            float param_5 = nl;
            float param_6 = nv;
            float param_7 = nh;
            float param_8 = optical.y;
            base = ((diffuse + (F * gsAnisotropicDV(param_2, param_3, param_4, param_5, param_6, param_7, param_8, gsBrushT))) * radiance) * nl;
        }
        else
        {
            PbrSurface param_9 = s;
            float3 param_10 = L;
            float3 param_11 = radiance;
            float4 param_12 = ext;
            float4 param_13 = optical;
            base = gsEvaluateDirectLight(param_9, param_10, param_11, param_12, param_13);
        }
    }
    float strength = fast::max(fast::max(gsSheen.x, gsSheen.y), gsSheen.z);
    if (strength > 0.0)
    {
        float param_14 = nh;
        float param_15 = gsSheen.w;
        float D = gsDistributionCharlie(param_14, param_15);
        float visibility = 0.25 / fast::max((nl + nv) - (nl * nv), 9.9999997473787516355514526367188e-05);
        float grazing = powr(1.0 - fast::min(nl, nv), 5.0);
        base = (base * (1.0 - (strength * grazing))) + ((gsSheen.xyz * radiance) * ((D * visibility) * nl));
    }
    nl = fast::max(dot(gsCoatN, L), 0.0);
    nv = fast::max(dot(gsCoatN, s.V), 9.9999997473787516355514526367188e-06);
    nh = fast::max(dot(gsCoatN, H), 0.0);
    if (ext.y <= 0.0)
    {
        return base;
    }
    float r = fast::max(ext.z, 0.04500000178813934326171875);
    float param_16 = vh;
    float3 param_17 = float3(0.039999999105930328369140625);
    float Fcoat = ext.y * gsFresnelSchlick(param_16, param_17).x;
    float param_18 = nh;
    float param_19 = r;
    float param_20 = nv;
    float param_21 = nl;
    float param_22 = r;
    float coat = (gsDistributionGGX(param_18, param_19) * gsGeometrySmith(param_20, param_21, param_22)) / fast::max(4.0 * nv, 9.9999997473787516355514526367188e-06);
    return mix(base, radiance * coat, float3(Fcoat));
}

static inline __attribute__((always_inline))
float gsDistanceAttenuation(thread const float& _distance, thread const float& range)
{
    if (range <= 0.0)
    {
        return 1.0;
    }
    float d = fast::max(_distance, 9.9999997473787516355514526367188e-05);
    float param = 1.0 - powr(d / range, 4.0);
    float window = gsSaturate(param);
    return (window * window) / (d * d);
}

static inline __attribute__((always_inline))
float gsSpotAttenuation(thread const float3& light_dir, thread const float3& to_fragment, thread const float& cos_inner, thread const float& cos_outer)
{
    float cos_angle = dot(fast::normalize(-light_dir), fast::normalize(-to_fragment));
    if (cos_outer >= cos_inner)
    {
        float param = cos_angle;
        return gsSaturate(param);
    }
    float param_1 = (cos_angle - cos_outer) / fast::max(cos_inner - cos_outer, 9.9999997473787516355514526367188e-06);
    return gsSaturate(param_1);
}

static inline __attribute__((always_inline))
float3 gsEvaluateLocalLight(thread const int& idx, thread const PbrSurface& surface, thread const float3& world_pos, thread float3& gsBrushT, constant Material& _865, thread float4& gsExt, thread float4& gsOptical, thread float4& gsSheen, thread float3& gsCoatN, constant Lights& _1993)
{
    int safe_idx = clamp(idx, 0, 127);
    GpuLight_1 light;
    light.position_range = _1993.u_lights[safe_idx].position_range;
    light.direction_cone = _1993.u_lights[safe_idx].direction_cone;
    light.color_intensity = _1993.u_lights[safe_idx].color_intensity;
    light.type_params = _1993.u_lights[safe_idx].type_params;
    if (light.type_params.w < 0.5)
    {
        return float3(0.0);
    }
    int type = int(light.type_params.x + 0.5);
    if (type == 0)
    {
        return float3(0.0);
    }
    float3 delta = light.position_range.xyz - world_pos;
    float dist = fast::max(length(delta), 9.9999997473787516355514526367188e-05);
    float range = light.position_range.w;
    if ((range > 0.0) && (dist >= range))
    {
        return float3(0.0);
    }
    float3 L = delta / float3(dist);
    float param = dist;
    float param_1 = range;
    float attenuation = gsDistanceAttenuation(param, param_1);
    if (type == 2)
    {
        float3 param_2 = light.direction_cone.xyz;
        float3 param_3 = delta;
        float param_4 = light.type_params.y;
        float param_5 = light.type_params.z;
        attenuation *= gsSpotAttenuation(param_2, param_3, param_4, param_5);
    }
    float3 radiance = (light.color_intensity.xyz * light.color_intensity.w) * attenuation;
    PbrSurface param_6 = surface;
    float3 param_7 = L;
    float3 param_8 = radiance;
    float4 param_9 = _865.u_material_extra;
    float4 param_10 = _865.u_material_color2;
    float3 _2578 = gsLayeredLight(param_6, param_7, param_8, param_9, param_10, gsBrushT, gsExt, gsOptical, gsSheen, gsCoatN);
    return _2578;
}

static inline __attribute__((always_inline))
float3 gsProceduralSky(thread const float3& dir, constant Environment& _1134)
{
    float param = (dir.y * 0.5) + 0.5;
    float t = gsSaturate(param);
    float3 sky = mix(_1134.u_ground_tint.xyz, _1134.u_sky_tint.xyz, float3(t));
    float param_1 = dot(fast::normalize(dir), float3(0.51214754581451416015625, 0.76822125911712646484375, 0.384110629558563232421875));
    float sun = powr(gsSaturate(param_1), 256.0);
    return (sky * _1134.u_env_params.x) + float3(sun * 8.0);
}

static inline __attribute__((always_inline))
float2 gsSaturate(thread const float2& v)
{
    return fast::clamp(v, float2(0.0), float2(1.0));
}

static inline __attribute__((always_inline))
float2 gsEnvBRDFApprox(thread const float& NoV, thread const float& roughness)
{
    float4 r = (float4(-1.0, -0.0274999998509883880615234375, -0.572000026702880859375, 0.02199999988079071044921875) * roughness) + float4(1.0, 0.0425000004470348358154296875, 1.03999996185302734375, -0.039999999105930328369140625);
    float a004 = (fast::min(r.x * r.x, exp2((-9.27999973297119140625) * NoV)) * r.x) + r.y;
    float2 ab = (float2(-1.03999996185302734375, 1.03999996185302734375) * a004) + r.zw;
    float2 param = ab;
    return gsSaturate(param);
}

static inline __attribute__((always_inline))
float3 gsFresnelSchlickRough(thread const float& cosTheta, thread const float3& F0, thread const float& roughness)
{
    float3 one = fast::max(float3(1.0 - roughness), F0);
    float f = powr(fast::clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
    return F0 + ((one - F0) * f);
}

static inline __attribute__((always_inline))
float3 gsEvaluateIBL(thread const PbrSurface& s, thread const float3& irradiance, thread const float3& prefiltered, thread const float2& brdf)
{
    float NoV = fast::max(dot(s.N, s.V), 9.9999997473787516355514526367188e-06);
    float param = NoV;
    float3 param_1 = s.F0;
    float param_2 = s.roughness;
    float3 F = gsFresnelSchlickRough(param, param_1, param_2);
    float3 kS = F;
    float3 kD = (float3(1.0) - kS) * (1.0 - s.metallic);
    float3 diffuse = (kD * irradiance) * s.albedo;
    float3 specular = prefiltered * ((F * brdf.x) + float3(brdf.y));
    return (diffuse + specular) * s.ao;
}

static inline __attribute__((always_inline))
float3 gsRefractedColor(thread const float3& position, thread const float3& N, thread const float3& V, thread const float& ior, thread const float& roughness, thread const float& thickness, constant PerFrame& _1031, texture2d<float> u_background, sampler u_backgroundSmplr, thread float4& gl_FragCoord)
{
    float2 size = float2(int2(u_background.get_width(), u_background.get_height()));
    float2 uv = gl_FragCoord.xy / size;
    if (thickness > 0.0)
    {
        float3 ray = refract(-V, N, 1.0 / ior);
        float4 start = _1031.u_view_projection * float4(position, 1.0);
        float4 endPos = _1031.u_view_projection * float4(position + (ray * thickness), 1.0);
        bool _1851 = start.w > 9.9999997473787516355514526367188e-06;
        bool _1857;
        if (_1851)
        {
            _1857 = endPos.w > 9.9999997473787516355514526367188e-06;
        }
        else
        {
            _1857 = _1851;
        }
        if (_1857)
        {
            float2 shift = ((((endPos.xy / float2(endPos.w)) - (start.xy / float2(start.w))) * 0.5) * _1031.u_viewport_params.xy) / size;
            float2 edge = fast::min(uv + shift, (float2(1.0) - uv) - shift);
            uv += (shift * smoothstep(0.0, 0.02999999932944774627685546875, fast::min(edge.x, edge.y)));
        }
    }
    float3 center = u_background.sample(u_backgroundSmplr, uv, level(0.0)).xyz;
    float spread = (roughness * roughness) * fast::clamp((ior - 1.0) * 2.0, 0.0, 1.0);
    if (spread < 0.00999999977648258209228515625)
    {
        return center;
    }
    float2 d = ((float2(0.790000021457672119140625, 0.37000000476837158203125) * spread) * 0.02500000037252902984619140625) * size.y;
    float2 a = d / size;
    float2 b = float2(-d.y, d.x) / size;
    return (((((center * 2.0) + u_background.sample(u_backgroundSmplr, (uv + a), level(0.0)).xyz) + u_background.sample(u_backgroundSmplr, (uv - a), level(0.0)).xyz) + u_background.sample(u_backgroundSmplr, (uv + b), level(0.0)).xyz) + u_background.sample(u_backgroundSmplr, (uv - b), level(0.0)).xyz) / float3(6.0);
}

static inline __attribute__((always_inline))
float gsLuminance(thread const float3& c)
{
    return dot(c, float3(0.2125999927520751953125, 0.715200006961822509765625, 0.072200000286102294921875));
}

static inline __attribute__((always_inline))
float3 gsHeatmapColor(thread const float& t)
{
    float3 c0 = float3(0.07999999821186065673828125, 0.14000000059604644775390625, 0.550000011920928955078125);
    float3 c1 = float3(0.0500000007450580596923828125, 0.7200000286102294921875, 0.87999999523162841796875);
    float3 c2 = float3(0.180000007152557373046875, 0.87999999523162841796875, 0.300000011920928955078125);
    float3 c3 = float3(0.980000019073486328125, 0.819999992847442626953125, 0.119999997317790985107421875);
    float3 c4 = float3(0.949999988079071044921875, 0.180000007152557373046875, 0.14000000059604644775390625);
    if (t < 0.25)
    {
        return mix(c0, c1, float3(t * 4.0));
    }
    if (t < 0.5)
    {
        return mix(c1, c2, float3((t - 0.25) * 4.0));
    }
    if (t < 0.75)
    {
        return mix(c2, c3, float3((t - 0.5) * 4.0));
    }
    return mix(c3, c4, float3(fast::clamp((t - 0.75) * 4.0, 0.0, 1.0)));
}

fragment main0_out main0(main0_in in [[stage_in]], constant PerFrame& _1031 [[buffer(0)]], constant Lights& _1993 [[buffer(1)]], constant Environment& _1134 [[buffer(2)]], constant Material& _865 [[buffer(8)]], texture2d<float> u_sheen_map [[texture(0)]], texture2d<float> u_coat_normal [[texture(1)]], texture2d<float> u_anisotropy_map [[texture(2)]], texturecube<float> u_irradiance_map [[texture(3)]], texturecube<float> u_prefilter_map [[texture(4)]], texture2d<float> u_brdf_lut [[texture(5)]], texture2d<float> u_light_grid [[texture(6)]], texture2d<float> u_shadow_map [[texture(7)]], texture2d<float> u_base_color [[texture(9)]], texture2d<float> u_metallic_roughness [[texture(10)]], texture2d<float> u_normal [[texture(11)]], texture2d<float> u_occlusion [[texture(12)]], texture2d<float> u_emissive [[texture(13)]], texture2d<float> u_background [[texture(14)]], texture2d<float> u_surface_map [[texture(15)]], sampler u_sheen_mapSmplr [[sampler(0)]], sampler u_coat_normalSmplr [[sampler(1)]], sampler u_anisotropy_mapSmplr [[sampler(2)]], sampler u_irradiance_mapSmplr [[sampler(3)]], sampler u_prefilter_mapSmplr [[sampler(4)]], sampler u_brdf_lutSmplr [[sampler(5)]], sampler u_light_gridSmplr [[sampler(6)]], sampler u_shadow_mapSmplr [[sampler(7)]], sampler u_base_colorSmplr [[sampler(9)]], sampler u_metallic_roughnessSmplr [[sampler(10)]], sampler u_normalSmplr [[sampler(11)]], sampler u_occlusionSmplr [[sampler(12)]], sampler u_emissiveSmplr [[sampler(13)]], sampler u_backgroundSmplr [[sampler(14)]], sampler u_surface_mapSmplr [[sampler(15)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float3 gsBrushT = float3(1.0, 0.0, 0.0);
    float4 base_color = _865.u_base_color_factor;
    float4 gsExt;
    float4 gsOptical;
    float4 gsSheen;
    float3 gsCoatN;
    if (_865.u_texture_mask.x > 0.5)
    {
        if (_865.u_texture_mask.x > 1.5)
        {
            float2 sizePx = float2(int2(u_base_color.get_width(), u_base_color.get_height()));
            float2 uv = fract(in.v_uv0);
            float2 indexUV = (floor(uv * 64.0) + float2(0.5)) / sizePx;
            float4 page = floor((u_base_color.sample(u_base_colorSmplr, indexUV, level(0.0)) * 255.0) + float4(0.5));
            float2 localUV = fract(uv * page.z);
            float2 pixel = ((page.xy * 128.0) + float2(1.0, 65.0)) + (localUV * 126.0);
            float4 albedo = u_base_color.sample(u_base_colorSmplr, (pixel / sizePx), level(0.0));
            float4 _2708 = albedo;
            float4 _2713 = albedo;
            float4 _2726 = albedo;
            float3 _2729 = mix(_2708.xyz / float3(12.9200000762939453125), powr((_2713.xyz + float3(0.054999999701976776123046875)) / float3(1.05499994754791259765625), float3(2.400000095367431640625)), step(float3(0.040449999272823333740234375), _2726.xyz));
            albedo.x = _2729.x;
            albedo.y = _2729.y;
            albedo.z = _2729.z;
            if (page.w > 0.5)
            {
                float2 border = fast::min(localUV, float2(1.0) - localUV);
                float line = 1.0 - smoothstep(0.0030000000260770320892333984375, 0.01200000010430812835693359375, fast::min(border.x, border.y));
                float4 _2757 = albedo;
                float3 _2764 = mix(_2757.xyz, float3(1.0, 0.310000002384185791015625, 0.0199999995529651641845703125), float3(line));
                albedo.x = _2764.x;
                albedo.y = _2764.y;
                albedo.z = _2764.z;
            }
            base_color *= albedo;
        }
        else
        {
            base_color *= u_base_color.sample(u_base_colorSmplr, in.v_uv0);
        }
    }
    float metallic = _865.u_material_params0.x;
    float roughness = _865.u_material_params0.y;
    if (_865.u_texture_mask.y > 0.5)
    {
        float4 mr = u_metallic_roughness.sample(u_metallic_roughnessSmplr, in.v_uv0);
        metallic *= mr.z;
        roughness *= mr.y;
    }
    float occlusion = 1.0;
    if (_865.u_texture_mask.w > 0.5)
    {
        float ao = u_occlusion.sample(u_occlusionSmplr, in.v_uv0).x;
        occlusion = mix(1.0, ao, _865.u_material_params0.w);
    }
    float3 emissive = _865.u_emissive_factor.xyz * _865.u_emissive_factor.w;
    if (_865.u_material_extra.x > 0.5)
    {
        emissive *= u_emissive.sample(u_emissiveSmplr, in.v_uv0).xyz;
    }
    float alpha = base_color.w;
    int alpha_mode = int(_865.u_material_params1.y + 0.5);
    bool _2848 = alpha_mode == 1;
    bool _2855;
    if (_2848)
    {
        _2855 = alpha < _865.u_material_params1.x;
    }
    else
    {
        _2855 = _2848;
    }
    if (_2855)
    {
        discard_fragment();
    }
    float3 N = fast::normalize(in.v_normal);
    if (_865.u_texture_mask.z > 0.5)
    {
        float3 T = fast::normalize(in.v_tangent.xyz - (N * dot(N, in.v_tangent.xyz)));
        float3 B = cross(N, T) * in.v_tangent.w;
        float3 n_ts = (u_normal.sample(u_normalSmplr, in.v_uv0).xyz * 2.0) - float3(1.0);
        float3 _2896 = n_ts;
        float2 _2898 = _2896.xy * _865.u_material_params0.z;
        n_ts.x = _2898.x;
        n_ts.y = _2898.y;
        N = fast::normalize(float3x3(float3(T), float3(B), float3(N)) * n_ts);
    }
    float3 V = fast::normalize(_1031.u_camera_position.xyz - in.v_world_position);
    bool _2931 = _865.u_material_params1.z > 0.5;
    bool _2938;
    if (_2931)
    {
        _2938 = dot(N, V) < 0.0;
    }
    else
    {
        _2938 = _2931;
    }
    if (_2938)
    {
        N = -N;
    }
    float3 param = N;
    float3 param_1 = V;
    float3 param_2 = base_color.xyz;
    float3 param_3 = emissive;
    float param_4 = roughness;
    float param_5 = metallic;
    gsApplyGraph(param, param_1, param_2, param_3, param_4, param_5, _865, in.v_uv0, _1031, in.v_world_position);
    base_color.x = param_2.x;
    base_color.y = param_2.y;
    base_color.z = param_2.z;
    emissive = param_3;
    roughness = param_4;
    metallic = param_5;
    int shading_model = int(_865.u_material_params1.w + 0.5);
    if (shading_model == 2)
    {
        out.out_color = float4(fast::max((base_color.xyz * occlusion) + emissive, float3(0.0)), alpha);
        return out;
    }
    float3 param_6 = N;
    float3 param_7 = V;
    float3 param_8 = base_color.xyz;
    float param_9 = metallic;
    float param_10 = roughness;
    float param_11 = occlusion;
    float3 param_12 = emissive;
    int param_13 = shading_model;
    PbrSurface surface = gsMakeSurface(param_6, param_7, param_8, param_9, param_10, param_11, param_12, param_13);
    float3 param_14 = N;
    float3 param_15 = V;
    gsGatherPhysical(param_14, param_15, _865, in.v_uv0, gsExt, gsOptical, gsSheen, gsCoatN, u_surface_map, u_surface_mapSmplr, in.v_uv1, u_sheen_map, u_sheen_mapSmplr, in.v_normal, in.v_tangent, u_coat_normal, u_coat_normalSmplr, u_anisotropy_map, u_anisotropy_mapSmplr);
    float4 optical = gsOptical;
    float4 lobes = gsExt;
    float3 coatN = gsCoatN;
    bool lit = (shading_model == 0) || (shading_model == 1);
    float _3029;
    if (lit)
    {
        _3029 = lobes.w;
    }
    else
    {
        _3029 = 0.0;
    }
    float transmission = _3029;
    float _3038;
    if (lit)
    {
        _3038 = lobes.y;
    }
    else
    {
        _3038 = 0.0;
    }
    float coat = _3038;
    float _3047;
    if (lit)
    {
        _3047 = optical.x;
    }
    else
    {
        _3047 = 1.5;
    }
    float eta = _3047;
    if (lit)
    {
        float f = (eta - 1.0) / (eta + 1.0);
        surface.F0 = mix(float3(f * f), surface.albedo, float3(surface.metallic));
        surface.albedo *= (1.0 - transmission);
        if (optical.y > 0.0)
        {
            float3 param_16 = N;
            float4 param_17 = in.v_tangent;
            float param_18 = optical.z;
            gsBrushT = gsTangent(param_16, param_17, param_18);
        }
    }
    float3 color = float3(0.0);
    int debug_cascade = -1;
    int tile_local_count = 0;
    float2 fp_tile_fract = float2(0.5);
    int total_lights = clamp(int(_1993.u_light_count_params.x + 0.5), 0, 128);
    int dir_lights = clamp(int(_1993.u_light_count_params.y + 0.5), 0, total_lights);
    bool _3114 = _1993.u_light_count_params.z > 0.5;
    bool _3120;
    if (_3114)
    {
        _3120 = _1993.u_fp_grid_params.y > 0.5;
    }
    else
    {
        _3120 = _3114;
    }
    bool _3126;
    if (_3120)
    {
        _3126 = _1993.u_fp_grid_params.z > 0.5;
    }
    else
    {
        _3126 = _3120;
    }
    bool use_fp = _3126;
    GpuLight_1 light;
    int param_22;
    for (int i = 0; i < 128; i++)
    {
        if (i >= dir_lights)
        {
            break;
        }
        light.position_range = _1993.u_lights[i].position_range;
        light.direction_cone = _1993.u_lights[i].direction_cone;
        light.color_intensity = _1993.u_lights[i].color_intensity;
        light.type_params = _1993.u_lights[i].type_params;
        if (light.type_params.w < 0.5)
        {
            continue;
        }
        float3 light_dir = light.direction_cone.xyz;
        if (dot(light_dir, light_dir) < 9.9999999392252902907785028219223e-09)
        {
            light_dir = float3(0.0, -1.0, 0.0);
        }
        float3 L = -fast::normalize(light_dir);
        float3 radiance = light.color_intensity.xyz * light.color_intensity.w;
        float shadow_factor = 1.0;
        if (i == 0)
        {
            int cascade_idx = -1;
            float3 param_19 = in.v_world_position;
            float3 param_20 = N;
            float3 param_21 = L;
            float _3194 = gsShadowFactor(param_19, param_20, param_21, param_22, _1031, gl_FragCoord, _1993, u_shadow_map, u_shadow_mapSmplr);
            cascade_idx = param_22;
            shadow_factor = _3194;
            debug_cascade = cascade_idx;
        }
        PbrSurface param_23 = surface;
        float3 param_24 = L;
        float3 param_25 = radiance * shadow_factor;
        float4 param_26 = _865.u_material_extra;
        float4 param_27 = _865.u_material_color2;
        float3 _3211 = gsLayeredLight(param_23, param_24, param_25, param_26, param_27, gsBrushT, gsExt, gsOptical, gsSheen, gsCoatN);
        color += _3211;
    }
    if (total_lights > dir_lights)
    {
        if (use_fp)
        {
            float4 fp_clip = _1031.u_view_projection * float4(in.v_world_position, 1.0);
            float2 fp_uv = fast::clamp(((fp_clip.xy / float2(fast::max(abs(fp_clip.w), 9.9999997473787516355514526367188e-06))) * 0.5) + float2(0.5), float2(0.0), float2(0.999989986419677734375));
            float tile_size = fast::max(_1993.u_fp_grid_params.x, 1.0);
            float tiles_x = fast::max(_1993.u_fp_grid_params.y, 1.0);
            float tiles_y = fast::max(_1993.u_fp_grid_params.z, 1.0);
            float2 tile_f = (fp_uv * _1031.u_viewport_params.xy) / float2(tile_size);
            fp_tile_fract = fract(tile_f);
            int tx = clamp(int(floor(tile_f.x)), 0, int(tiles_x) - 1);
            int ty = clamp(int(floor(tile_f.y)), 0, int(tiles_y) - 1);
            float grid_w = tiles_x * 8.0;
            float v_coord = (float(ty) + 0.5) / tiles_y;
            float base_x = float(tx * 8);
            float4 header = u_light_grid.sample(u_light_gridSmplr, float2((base_x + 0.5) / grid_w, v_coord), level(0.0));
            tile_local_count = clamp(int((header.x * 255.0) + 0.5), 0, 31);
            float4 _3339;
            for (int k = 0; k < 8; k++)
            {
                int slot_base = k * 4;
                if (slot_base > tile_local_count)
                {
                    break;
                }
                if (k == 0)
                {
                    _3339 = header;
                }
                else
                {
                    _3339 = u_light_grid.sample(u_light_gridSmplr, float2(((base_x + float(k)) + 0.5) / grid_w, v_coord), level(0.0));
                }
                float4 pack = _3339;
                int idx0 = int((pack.x * 255.0) + 0.5);
                int idx1 = int((pack.y * 255.0) + 0.5);
                int idx2 = int((pack.z * 255.0) + 0.5);
                int idx3 = int((pack.w * 255.0) + 0.5);
                if ((k > 0) && (slot_base <= tile_local_count))
                {
                    int param_28 = idx0;
                    PbrSurface param_29 = surface;
                    float3 param_30 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_28, param_29, param_30, gsBrushT, _865, gsExt, gsOptical, gsSheen, gsCoatN, _1993);
                }
                if ((slot_base + 1) <= tile_local_count)
                {
                    int param_31 = idx1;
                    PbrSurface param_32 = surface;
                    float3 param_33 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_31, param_32, param_33, gsBrushT, _865, gsExt, gsOptical, gsSheen, gsCoatN, _1993);
                }
                if ((slot_base + 2) <= tile_local_count)
                {
                    int param_34 = idx2;
                    PbrSurface param_35 = surface;
                    float3 param_36 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_34, param_35, param_36, gsBrushT, _865, gsExt, gsOptical, gsSheen, gsCoatN, _1993);
                }
                if ((slot_base + 3) <= tile_local_count)
                {
                    int param_37 = idx3;
                    PbrSurface param_38 = surface;
                    float3 param_39 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_37, param_38, param_39, gsBrushT, _865, gsExt, gsOptical, gsSheen, gsCoatN, _1993);
                }
            }
        }
        else
        {
            for (int i_1 = 0; i_1 < 128; i_1++)
            {
                int idx = dir_lights + i_1;
                if (idx >= total_lights)
                {
                    break;
                }
                int param_40 = idx;
                PbrSurface param_41 = surface;
                float3 param_42 = in.v_world_position;
                color += gsEvaluateLocalLight(param_40, param_41, param_42, gsBrushT, _865, gsExt, gsOptical, gsSheen, gsCoatN, _1993);
            }
            tile_local_count = total_lights - dir_lights;
        }
    }
    float3 direct = color;
    color = float3(0.0);
    color += (((_1993.u_ambient_color.xyz * _1993.u_ambient_color.w) * surface.albedo) * surface.ao);
    float3 R = reflect(-V, N);
    bool _3504;
    if (lit)
    {
        _3504 = optical.y > 0.0;
    }
    else
    {
        _3504 = lit;
    }
    if (_3504)
    {
        float3 bent = V - (gsBrushT * dot(gsBrushT, V));
        float weight = optical.y * (1.0 - surface.roughness);
        if (dot(bent, bent) > 9.9999999747524270787835121154785e-07)
        {
            R = reflect(-V, fast::normalize(mix(N, fast::normalize(bent), float3(weight))));
        }
    }
    float param_43 = fast::max(dot(coatN, V), 0.0);
    float3 param_44 = float3(0.039999999105930328369140625);
    float coatF = coat * gsFresnelSchlick(param_43, param_44).x;
    bool _3551 = eta == 1.0;
    bool _3557;
    if (_3551)
    {
        _3557 = surface.metallic == 0.0;
    }
    else
    {
        _3557 = _3551;
    }
    bool indexMatched = _3557;
    float NoV = fast::max(dot(N, V), 9.9999997473787516355514526367188e-06);
    if (_1134.u_ibl_params.x > 0.5)
    {
        float3 irradiance;
        float3 prefiltered;
        float2 brdf;
        if (_1134.u_ibl_params.z > 1.5)
        {
            irradiance = u_irradiance_map.sample(u_irradiance_mapSmplr, N).xyz;
            float mip_levels = fast::max(_1134.u_ibl_params.y, 1.0);
            float lod = surface.roughness * (mip_levels - 1.0);
            prefiltered = u_prefilter_map.sample(u_prefilter_mapSmplr, R, level(lod)).xyz;
            brdf = u_brdf_lut.sample(u_brdf_lutSmplr, float2(NoV, surface.roughness)).xy;
        }
        else
        {
            float3 param_45 = N;
            irradiance = gsProceduralSky(param_45, _1134);
            float3 param_46 = R;
            prefiltered = gsProceduralSky(param_46, _1134);
            float param_47 = NoV;
            float param_48 = surface.roughness;
            brdf = gsEnvBRDFApprox(param_47, param_48);
        }
        if (indexMatched)
        {
            color += (((irradiance * surface.albedo) * surface.ao) * _1134.u_env_params.x);
        }
        else
        {
            PbrSurface param_49 = surface;
            float3 param_50 = irradiance;
            float3 param_51 = prefiltered;
            float2 param_52 = brdf;
            color += (gsEvaluateIBL(param_49, param_50, param_51, param_52) * _1134.u_env_params.x);
        }
        float rim = powr(1.0 - fast::min(NoV, 1.0), 3.0);
        color += (((((gsSheen.xyz * irradiance) * rim) * (0.25 + (0.5 * gsSheen.w))) * surface.ao) * _1134.u_env_params.x);
    }
    if (transmission > 0.0)
    {
        float3 _3681;
        if (indexMatched)
        {
            _3681 = float3(0.0);
        }
        else
        {
            float param_53 = NoV;
            float3 param_54 = surface.F0;
            _3681 = gsFresnelSchlick(param_53, param_54);
        }
        float3 fresnel = _3681;
        float3 through = (((float3(1.0) - fresnel) * (1.0 - surface.metallic)) * transmission) * base_color.xyz;
        bool _3707 = _865.u_attenuation.w > 0.0;
        bool _3713;
        if (_3707)
        {
            _3713 = optical.w > 0.0;
        }
        else
        {
            _3713 = _3707;
        }
        if (_3713)
        {
            through *= powr(fast::clamp(_865.u_attenuation.xyz, float3(9.9999999747524270787835121154785e-07), float3(1.0)), float3(optical.w / _865.u_attenuation.w));
        }
        if (_865.u_map_params.w > 0.5)
        {
            float3 param_55 = in.v_world_position;
            float3 param_56 = N;
            float3 param_57 = V;
            float param_58 = eta;
            float param_59 = surface.roughness;
            float param_60 = optical.w;
            color += (through * gsRefractedColor(param_55, param_56, param_57, param_58, param_59, param_60, _1031, u_background, u_backgroundSmplr, gl_FragCoord));
            if (alpha_mode != 2)
            {
                alpha = 1.0;
            }
        }
        else
        {
            float coverage = (alpha_mode == 2) ? alpha : 1.0;
            float3 param_61 = through;
            float param_62 = gsLuminance(param_61);
            alpha = coverage * (1.0 - (gsSaturate(param_62) * (1.0 - coatF)));
        }
    }
    color = direct + ((color + surface.emissive) * (1.0 - coatF));
    bool _3785 = coat > 0.0;
    bool _3791;
    if (_3785)
    {
        _3791 = _1134.u_ibl_params.x > 0.5;
    }
    else
    {
        _3791 = _3785;
    }
    if (_3791)
    {
        float r = fast::max(lobes.z, 0.04500000178813934326171875);
        float3 coatR = reflect(-V, coatN);
        float3 _3807;
        if (_1134.u_ibl_params.z > 1.5)
        {
            _3807 = u_prefilter_map.sample(u_prefilter_mapSmplr, coatR, level(r * fast::max(_1134.u_ibl_params.y - 1.0, 0.0))).xyz;
        }
        else
        {
            float3 param_63 = coatR;
            _3807 = gsProceduralSky(param_63, _1134);
        }
        float3 env = _3807;
        float param_64 = fast::max(dot(coatN, V), 9.9999997473787516355514526367188e-06);
        float param_65 = r;
        float2 ab = gsEnvBRDFApprox(param_64, param_65);
        color += ((((env * coat) * ((0.039999999105930328369140625 * ab.x) + ab.y)) * surface.ao) * _1134.u_env_params.x);
    }
    if (((_865.u_map_params.w < 0.5) && (transmission > 0.0)) && (alpha_mode == 2))
    {
        color *= base_color.w;
    }
    bool _3869 = _1993.u_shadow_options.w > 0.5;
    bool _3875;
    if (_3869)
    {
        _3875 = _1993.u_shadow_params.x > 0.5;
    }
    else
    {
        _3875 = _3869;
    }
    if (_3875)
    {
        float3 cascade_tint = float3(0.3499999940395355224609375, 0.449999988079071044921875, 0.64999997615814208984375);
        if (debug_cascade == 0)
        {
            cascade_tint = float3(0.1500000059604644775390625, 0.949999988079071044921875, 0.3499999940395355224609375);
        }
        else
        {
            if (debug_cascade == 1)
            {
                cascade_tint = float3(0.980000019073486328125, 0.85000002384185791015625, 0.1500000059604644775390625);
            }
            else
            {
                if (debug_cascade == 2)
                {
                    cascade_tint = float3(1.0, 0.449999988079071044921875, 0.119999997317790985107421875);
                }
                else
                {
                    if (debug_cascade == 3)
                    {
                        cascade_tint = float3(0.89999997615814208984375, 0.20000000298023223876953125, 0.87999999523162841796875);
                    }
                }
            }
        }
        float3 param_66 = color;
        color = mix(color, cascade_tint * fast::max(gsLuminance(param_66) + 0.3499999940395355224609375, 0.4000000059604644775390625), float3(0.4199999868869781494140625));
    }
    if (_1993.u_light_count_params.w > 0.5)
    {
        float heat = fast::clamp(float(tile_local_count) / 10.0, 0.0, 1.0);
        float param_67 = heat;
        float3 heat_col = gsHeatmapColor(param_67);
        bool _3937 = fp_tile_fract.x < 0.0500000007450580596923828125;
        bool _3944;
        if (!_3937)
        {
            _3944 = fp_tile_fract.y < 0.0500000007450580596923828125;
        }
        else
        {
            _3944 = _3937;
        }
        float edge = _3944 ? 0.180000007152557373046875 : 0.0;
        color = mix(color, (heat_col * 1.14999997615814208984375) + float3(edge), float3(0.579999983310699462890625));
    }
    out.out_color = float4(fast::max(color, float3(0.0)), alpha);
    return out;
}
