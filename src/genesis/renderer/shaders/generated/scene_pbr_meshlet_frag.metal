#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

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

struct GpuLight_1
{
    float4 position_range;
    float4 direction_cone;
    float4 color_intensity;
    float4 type_params;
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
    float4 v_meshlet_info [[user(locn5)]];
};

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
float gsShadowSplit(thread const int& c, constant Lights& _1255)
{
    if (c == 0)
    {
        return _1255.u_shadow_splits.x;
    }
    if (c == 1)
    {
        return _1255.u_shadow_splits.y;
    }
    if (c == 2)
    {
        return _1255.u_shadow_splits.z;
    }
    return _1255.u_shadow_splits.w;
}

static inline __attribute__((always_inline))
float gsShadowScale(thread const int& c, constant Lights& _1255)
{
    if (c == 0)
    {
        return _1255.u_shadow_cascade_scales.x;
    }
    if (c == 1)
    {
        return _1255.u_shadow_cascade_scales.y;
    }
    if (c == 2)
    {
        return _1255.u_shadow_cascade_scales.z;
    }
    return _1255.u_shadow_cascade_scales.w;
}

static inline __attribute__((always_inline))
float4x4 gsShadowMatrix(thread const int& c, constant Lights& _1255)
{
    if (c == 0)
    {
        return _1255.u_shadow_matrices[0];
    }
    if (c == 1)
    {
        return _1255.u_shadow_matrices[1];
    }
    if (c == 2)
    {
        return _1255.u_shadow_matrices[2];
    }
    return _1255.u_shadow_matrices[3];
}

static inline __attribute__((always_inline))
float gsSampleCascadeShadow(thread const int& c, thread const int& cascade_count, thread const float3& world_pos, thread const float3& N, thread const float3& L, constant Lights& _1255, constant PerFrame& _1391, thread float4& gl_FragCoord, texture2d<float> u_shadow_map, sampler u_shadow_mapSmplr)
{
    int param = c;
    float scale = fast::max(gsShadowScale(param, _1255), 1.0);
    float NoL = fast::clamp(dot(N, L), 0.0, 1.0);
    float normal_bias = (_1255.u_shadow_params.w * scale) * (1.0 - (0.449999988079071044921875 * NoL));
    float slope_bias = (_1255.u_shadow_params.z * mix(2.5, 1.0, NoL)) * sqrt(scale);
    float3 biased_pos = world_pos + (N * normal_bias);
    int param_1 = c;
    float4 lp = gsShadowMatrix(param_1, _1255) * float4(biased_pos, 1.0);
    if (abs(lp.w) < 9.9999999747524270787835121154785e-07)
    {
        return 1.0;
    }
    float3 proj = lp.xyz / float3(lp.w);
    float _1395;
    if (_1391.u_backend_params.y > 0.5)
    {
        _1395 = proj.z;
    }
    else
    {
        _1395 = (proj.z * 0.5) + 0.5;
    }
    float current_depth = _1395;
    float2 tile_uv = (proj.xy * 0.5) + float2(0.5);
    bool _1414 = tile_uv.x <= 0.0;
    bool _1421;
    if (!_1414)
    {
        _1421 = tile_uv.x >= 1.0;
    }
    else
    {
        _1421 = _1414;
    }
    bool _1428;
    if (!_1421)
    {
        _1428 = tile_uv.y <= 0.0;
    }
    else
    {
        _1428 = _1421;
    }
    bool _1435;
    if (!_1428)
    {
        _1435 = tile_uv.y >= 1.0;
    }
    else
    {
        _1435 = _1428;
    }
    if ((_1435 || (current_depth <= 0.0)) || (current_depth >= 1.0))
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
    float atlas_texel = _1255.u_shadow_params.y;
    float2 atlas_uv = tile_origin + (tile_uv * tile_scale);
    float2 uv_min = tile_origin + float2(atlas_texel * 1.5);
    float2 uv_max = (tile_origin + float2(tile_scale)) - float2(atlas_texel * 1.5);
    float ign = fract(52.98291778564453125 * fract(dot(gl_FragCoord.xy, float2(0.067110560834407806396484375, 0.005837149918079376220703125))));
    float angle0 = ign * 6.283185482025146484375;
    float radius = fast::max(_1255.u_shadow_options.x, 0.0) * atlas_texel;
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
float gsShadowFactor(thread const float3& world_pos, thread const float3& N, thread const float3& L, thread int& out_cascade, constant Lights& _1255, constant PerFrame& _1391, thread float4& gl_FragCoord, texture2d<float> u_shadow_map, sampler u_shadow_mapSmplr)
{
    out_cascade = -1;
    if (_1255.u_shadow_params.x < 0.5)
    {
        return 1.0;
    }
    int cascade_count = clamp(int(_1255.u_shadow_options.z + 0.5), 1, 4);
    float view_z = -(_1391.u_view * float4(world_pos, 1.0)).z;
    int param = cascade_count - 1;
    float max_dist = gsShadowSplit(param, _1255);
    if ((view_z <= 0.0) || (view_z > max_dist))
    {
        return 1.0;
    }
    int c = cascade_count - 1;
    if (view_z <= _1255.u_shadow_splits.x)
    {
        c = 0;
    }
    else
    {
        bool _1626 = cascade_count > 1;
        bool _1633;
        if (_1626)
        {
            _1633 = view_z <= _1255.u_shadow_splits.y;
        }
        else
        {
            _1633 = _1626;
        }
        if (_1633)
        {
            c = 1;
        }
        else
        {
            bool _1638 = cascade_count > 2;
            bool _1645;
            if (_1638)
            {
                _1645 = view_z <= _1255.u_shadow_splits.z;
            }
            else
            {
                _1645 = _1638;
            }
            if (_1645)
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
    float shadow = gsSampleCascadeShadow(param_1, param_2, param_3, param_4, param_5, _1255, _1391, gl_FragCoord, u_shadow_map, u_shadow_mapSmplr);
    if ((c + 1) < cascade_count)
    {
        int param_6 = c;
        float split_far = gsShadowSplit(param_6, _1255);
        float _1674;
        if (c == 0)
        {
            _1674 = 0.0;
        }
        else
        {
            int param_7 = c - 1;
            _1674 = gsShadowSplit(param_7, _1255);
        }
        float split_near = _1674;
        float blend_band = fast::max((split_far - split_near) * 0.119999997317790985107421875, 0.25);
        if (view_z > (split_far - blend_band))
        {
            float t = fast::clamp((view_z - (split_far - blend_band)) / blend_band, 0.0, 1.0);
            int param_8 = c + 1;
            int param_9 = cascade_count;
            float3 param_10 = world_pos;
            float3 param_11 = N;
            float3 param_12 = L;
            float next_shadow = gsSampleCascadeShadow(param_8, param_9, param_10, param_11, param_12, _1255, _1391, gl_FragCoord, u_shadow_map, u_shadow_mapSmplr);
            shadow = mix(shadow, next_shadow, t);
        }
    }
    float dist_fade = 1.0 - smoothstep(max_dist * 0.87999999523162841796875, max_dist, view_z);
    float strength = fast::clamp(_1255.u_shadow_options.y, 0.0, 1.0);
    return mix(1.0, mix(1.0, shadow, strength), dist_fade);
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
float3 gsFresnelSchlick(thread const float& cosTheta, thread const float3& F0)
{
    float f = powr(fast::clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
    return F0 + ((float3(1.0) - F0) * f);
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
float3 gsLayeredLight(thread const PbrSurface& s, thread const float3& L, thread const float3& radiance, thread const float4& ext, thread const float4& optical, thread float3& gsBrushT)
{
    bool _1048 = optical.x == 1.0;
    bool _1054;
    if (_1048)
    {
        _1054 = s.metallic == 0.0;
    }
    else
    {
        _1054 = _1048;
    }
    bool matched = _1054;
    bool _1057 = s.shading_mode > 1;
    bool _1075;
    if (!_1057)
    {
        bool _1062 = !matched;
        bool _1068;
        if (_1062)
        {
            _1068 = ext.y <= 0.0;
        }
        else
        {
            _1068 = _1062;
        }
        bool _1074;
        if (_1068)
        {
            _1074 = optical.y <= 0.0;
        }
        else
        {
            _1074 = _1068;
        }
        _1075 = _1074;
    }
    else
    {
        _1075 = _1057;
    }
    if (_1075)
    {
        PbrSurface param = s;
        float3 param_1 = L;
        float3 param_2 = radiance;
        float4 param_3 = ext;
        float4 param_4 = optical;
        return gsEvaluateDirectLight(param, param_1, param_2, param_3, param_4);
    }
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
            float param_5 = vh;
            float3 param_6 = s.F0;
            float3 F = gsFresnelSchlick(param_5, param_6);
            float3 diffuse = (((float3(1.0) - F) * (1.0 - s.metallic)) * s.albedo) / float3(3.1415927410125732421875);
            PbrSurface param_7 = s;
            float3 param_8 = L;
            float3 param_9 = H;
            float param_10 = nl;
            float param_11 = nv;
            float param_12 = nh;
            float param_13 = optical.y;
            base = ((diffuse + (F * gsAnisotropicDV(param_7, param_8, param_9, param_10, param_11, param_12, param_13, gsBrushT))) * radiance) * nl;
        }
        else
        {
            PbrSurface param_14 = s;
            float3 param_15 = L;
            float3 param_16 = radiance;
            float4 param_17 = ext;
            float4 param_18 = optical;
            base = gsEvaluateDirectLight(param_14, param_15, param_16, param_17, param_18);
        }
    }
    if (ext.y <= 0.0)
    {
        return base;
    }
    float r = fast::max(ext.z, 0.04500000178813934326171875);
    float param_19 = vh;
    float3 param_20 = float3(0.039999999105930328369140625);
    float Fcoat = ext.y * gsFresnelSchlick(param_19, param_20).x;
    float param_21 = nh;
    float param_22 = r;
    float param_23 = nv;
    float param_24 = nl;
    float param_25 = r;
    float coat = (gsDistributionGGX(param_21, param_22) * gsGeometrySmith(param_23, param_24, param_25)) / fast::max(4.0 * nv, 9.9999997473787516355514526367188e-06);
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
float3 gsEvaluateLocalLight(thread const int& idx, thread const PbrSurface& surface, thread const float3& world_pos, thread float3& gsBrushT, constant Lights& _1255, constant Material& _1840)
{
    int safe_idx = clamp(idx, 0, 127);
    GpuLight_1 light;
    light.position_range = _1255.u_lights[safe_idx].position_range;
    light.direction_cone = _1255.u_lights[safe_idx].direction_cone;
    light.color_intensity = _1255.u_lights[safe_idx].color_intensity;
    light.type_params = _1255.u_lights[safe_idx].type_params;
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
    float4 param_9 = _1840.u_material_extra;
    float4 param_10 = _1840.u_material_color2;
    return gsLayeredLight(param_6, param_7, param_8, param_9, param_10, gsBrushT);
}

static inline __attribute__((always_inline))
float3 gsProceduralSky(thread const float3& dir, constant Environment& _864)
{
    float param = (dir.y * 0.5) + 0.5;
    float t = gsSaturate(param);
    float3 sky = mix(_864.u_ground_tint.xyz, _864.u_sky_tint.xyz, float3(t));
    float param_1 = dot(fast::normalize(dir), float3(0.51214754581451416015625, 0.76822125911712646484375, 0.384110629558563232421875));
    float sun = powr(gsSaturate(param_1), 256.0);
    return (sky * _864.u_env_params.x) + float3(sun * 8.0);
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

static inline __attribute__((always_inline))
float3 gsMeshletClusterColor(thread const float& id)
{
    uint h = (uint(fast::max(id, 0.0) + 0.5) * 747796405u) + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    float r = float(h & 255u) / 255.0;
    float g = float((h >> 8u) & 255u) / 255.0;
    float b = float((h >> 16u) & 255u) / 255.0;
    float3 c = (float3(r, g, b) * 0.7200000286102294921875) + float3(0.2199999988079071044921875);
    return c * c;
}

static inline __attribute__((always_inline))
float3 gsSrgbToLinear(thread const float3& c)
{
    float3 lo = c / float3(12.9200000762939453125);
    float3 hi = powr((c + float3(0.054999999701976776123046875)) / float3(1.05499994754791259765625), float3(2.400000095367431640625));
    return select(hi, lo, c <= float3(0.040449999272823333740234375));
}

fragment main0_out main0(main0_in in [[stage_in]], constant PerFrame& _1391 [[buffer(0)]], constant Lights& _1255 [[buffer(1)]], constant Environment& _864 [[buffer(2)]], constant Material& _1840 [[buffer(8)]], texturecube<float> u_irradiance_map [[texture(3)]], texturecube<float> u_prefilter_map [[texture(4)]], texture2d<float> u_brdf_lut [[texture(5)]], texture2d<float> u_light_grid [[texture(6)]], texture2d<float> u_shadow_map [[texture(7)]], texture2d<float> u_base_color [[texture(9)]], texture2d<float> u_metallic_roughness [[texture(10)]], texture2d<float> u_normal [[texture(11)]], texture2d<float> u_occlusion [[texture(12)]], texture2d<float> u_emissive [[texture(13)]], sampler u_irradiance_mapSmplr [[sampler(3)]], sampler u_prefilter_mapSmplr [[sampler(4)]], sampler u_brdf_lutSmplr [[sampler(5)]], sampler u_light_gridSmplr [[sampler(6)]], sampler u_shadow_mapSmplr [[sampler(7)]], sampler u_base_colorSmplr [[sampler(9)]], sampler u_metallic_roughnessSmplr [[sampler(10)]], sampler u_normalSmplr [[sampler(11)]], sampler u_occlusionSmplr [[sampler(12)]], sampler u_emissiveSmplr [[sampler(13)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float3 gsBrushT = float3(1.0, 0.0, 0.0);
    float4 base_color = _1840.u_base_color_factor;
    if (_1840.u_texture_mask.x > 0.5)
    {
        base_color *= u_base_color.sample(u_base_colorSmplr, in.v_uv0);
    }
    float metallic = _1840.u_material_params0.x;
    float roughness = _1840.u_material_params0.y;
    if (_1840.u_texture_mask.y > 0.5)
    {
        float4 mr = u_metallic_roughness.sample(u_metallic_roughnessSmplr, in.v_uv0);
        metallic *= mr.z;
        roughness *= mr.y;
    }
    float occlusion = 1.0;
    if (_1840.u_texture_mask.w > 0.5)
    {
        float ao = u_occlusion.sample(u_occlusionSmplr, in.v_uv0).x;
        occlusion = mix(1.0, ao, _1840.u_material_params0.w);
    }
    float3 emissive = _1840.u_emissive_factor.xyz * _1840.u_emissive_factor.w;
    if (_1840.u_material_extra.x > 0.5)
    {
        emissive *= u_emissive.sample(u_emissiveSmplr, in.v_uv0).xyz;
    }
    float alpha = base_color.w;
    int alpha_mode = int(_1840.u_material_params1.y + 0.5);
    bool _2063 = alpha_mode == 1;
    bool _2070;
    if (_2063)
    {
        _2070 = alpha < _1840.u_material_params1.x;
    }
    else
    {
        _2070 = _2063;
    }
    if (_2070)
    {
        discard_fragment();
    }
    float3 N = fast::normalize(in.v_normal);
    if (_1840.u_texture_mask.z > 0.5)
    {
        float3 T = fast::normalize(in.v_tangent.xyz - (N * dot(N, in.v_tangent.xyz)));
        float3 B = cross(N, T) * in.v_tangent.w;
        float3 n_ts = (u_normal.sample(u_normalSmplr, in.v_uv0).xyz * 2.0) - float3(1.0);
        float3 _2115 = n_ts;
        float2 _2117 = _2115.xy * _1840.u_material_params0.z;
        n_ts.x = _2117.x;
        n_ts.y = _2117.y;
        N = fast::normalize(float3x3(float3(T), float3(B), float3(N)) * n_ts);
    }
    float3 V = fast::normalize(_1391.u_camera_position.xyz - in.v_world_position);
    bool _2152 = _1840.u_material_params1.z > 0.5;
    bool _2159;
    if (_2152)
    {
        _2159 = dot(N, V) < 0.0;
    }
    else
    {
        _2159 = _2152;
    }
    if (_2159)
    {
        N = -N;
    }
    int shading_model = int(_1840.u_material_params1.w + 0.5);
    if (shading_model == 2)
    {
        out.out_color = float4(fast::max((base_color.xyz * occlusion) + emissive, float3(0.0)), alpha);
        return out;
    }
    float3 param = N;
    float3 param_1 = V;
    float3 param_2 = base_color.xyz;
    float param_3 = metallic;
    float param_4 = roughness;
    float param_5 = occlusion;
    float3 param_6 = emissive;
    int param_7 = shading_model;
    PbrSurface surface = gsMakeSurface(param, param_1, param_2, param_3, param_4, param_5, param_6, param_7);
    float4 optical = _1840.u_material_color2;
    float4 lobes = _1840.u_material_extra;
    float3 coatN = N;
    bool lit = (shading_model == 0) || (shading_model == 1);
    float _2223;
    if (lit)
    {
        _2223 = lobes.w;
    }
    else
    {
        _2223 = 0.0;
    }
    float transmission = _2223;
    float _2232;
    if (lit)
    {
        _2232 = lobes.y;
    }
    else
    {
        _2232 = 0.0;
    }
    float coat = _2232;
    float _2241;
    if (lit)
    {
        _2241 = optical.x;
    }
    else
    {
        _2241 = 1.5;
    }
    float eta = _2241;
    if (lit)
    {
        float f = (eta - 1.0) / (eta + 1.0);
        surface.F0 = mix(float3(f * f), surface.albedo, float3(surface.metallic));
        surface.albedo *= (1.0 - transmission);
        if (optical.y > 0.0)
        {
            float3 param_8 = N;
            float4 param_9 = in.v_tangent;
            float param_10 = optical.z;
            gsBrushT = gsTangent(param_8, param_9, param_10);
        }
    }
    float3 color = float3(0.0);
    int debug_cascade = -1;
    int tile_local_count = 0;
    float2 fp_tile_fract = float2(0.5);
    int total_lights = clamp(int(_1255.u_light_count_params.x + 0.5), 0, 128);
    int dir_lights = clamp(int(_1255.u_light_count_params.y + 0.5), 0, total_lights);
    bool _2309 = _1255.u_light_count_params.z > 0.5;
    bool _2315;
    if (_2309)
    {
        _2315 = _1255.u_fp_grid_params.y > 0.5;
    }
    else
    {
        _2315 = _2309;
    }
    bool _2321;
    if (_2315)
    {
        _2321 = _1255.u_fp_grid_params.z > 0.5;
    }
    else
    {
        _2321 = _2315;
    }
    bool use_fp = _2321;
    GpuLight_1 light;
    int param_14;
    for (int i = 0; i < 128; i++)
    {
        if (i >= dir_lights)
        {
            break;
        }
        light.position_range = _1255.u_lights[i].position_range;
        light.direction_cone = _1255.u_lights[i].direction_cone;
        light.color_intensity = _1255.u_lights[i].color_intensity;
        light.type_params = _1255.u_lights[i].type_params;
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
            float3 param_11 = in.v_world_position;
            float3 param_12 = N;
            float3 param_13 = L;
            float _2389 = gsShadowFactor(param_11, param_12, param_13, param_14, _1255, _1391, gl_FragCoord, u_shadow_map, u_shadow_mapSmplr);
            cascade_idx = param_14;
            shadow_factor = _2389;
            debug_cascade = cascade_idx;
        }
        PbrSurface param_15 = surface;
        float3 param_16 = L;
        float3 param_17 = radiance * shadow_factor;
        float4 param_18 = _1840.u_material_extra;
        float4 param_19 = _1840.u_material_color2;
        color += gsLayeredLight(param_15, param_16, param_17, param_18, param_19, gsBrushT);
    }
    if (total_lights > dir_lights)
    {
        if (use_fp)
        {
            float4 fp_clip = _1391.u_view_projection * float4(in.v_world_position, 1.0);
            float2 fp_uv = fast::clamp(((fp_clip.xy / float2(fast::max(abs(fp_clip.w), 9.9999997473787516355514526367188e-06))) * 0.5) + float2(0.5), float2(0.0), float2(0.999989986419677734375));
            float tile_size = fast::max(_1255.u_fp_grid_params.x, 1.0);
            float tiles_x = fast::max(_1255.u_fp_grid_params.y, 1.0);
            float tiles_y = fast::max(_1255.u_fp_grid_params.z, 1.0);
            float2 tile_f = (fp_uv * _1391.u_viewport_params.xy) / float2(tile_size);
            fp_tile_fract = fract(tile_f);
            int tx = clamp(int(floor(tile_f.x)), 0, int(tiles_x) - 1);
            int ty = clamp(int(floor(tile_f.y)), 0, int(tiles_y) - 1);
            float grid_w = tiles_x * 8.0;
            float v_coord = (float(ty) + 0.5) / tiles_y;
            float base_x = float(tx * 8);
            float4 header = u_light_grid.sample(u_light_gridSmplr, float2((base_x + 0.5) / grid_w, v_coord), level(0.0));
            tile_local_count = clamp(int((header.x * 255.0) + 0.5), 0, 31);
            float4 _2534;
            for (int k = 0; k < 8; k++)
            {
                int slot_base = k * 4;
                if (slot_base > tile_local_count)
                {
                    break;
                }
                if (k == 0)
                {
                    _2534 = header;
                }
                else
                {
                    _2534 = u_light_grid.sample(u_light_gridSmplr, float2(((base_x + float(k)) + 0.5) / grid_w, v_coord), level(0.0));
                }
                float4 pack = _2534;
                int idx0 = int((pack.x * 255.0) + 0.5);
                int idx1 = int((pack.y * 255.0) + 0.5);
                int idx2 = int((pack.z * 255.0) + 0.5);
                int idx3 = int((pack.w * 255.0) + 0.5);
                if ((k > 0) && (slot_base <= tile_local_count))
                {
                    int param_20 = idx0;
                    PbrSurface param_21 = surface;
                    float3 param_22 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_20, param_21, param_22, gsBrushT, _1255, _1840);
                }
                if ((slot_base + 1) <= tile_local_count)
                {
                    int param_23 = idx1;
                    PbrSurface param_24 = surface;
                    float3 param_25 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_23, param_24, param_25, gsBrushT, _1255, _1840);
                }
                if ((slot_base + 2) <= tile_local_count)
                {
                    int param_26 = idx2;
                    PbrSurface param_27 = surface;
                    float3 param_28 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_26, param_27, param_28, gsBrushT, _1255, _1840);
                }
                if ((slot_base + 3) <= tile_local_count)
                {
                    int param_29 = idx3;
                    PbrSurface param_30 = surface;
                    float3 param_31 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_29, param_30, param_31, gsBrushT, _1255, _1840);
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
                int param_32 = idx;
                PbrSurface param_33 = surface;
                float3 param_34 = in.v_world_position;
                color += gsEvaluateLocalLight(param_32, param_33, param_34, gsBrushT, _1255, _1840);
            }
            tile_local_count = total_lights - dir_lights;
        }
    }
    float3 direct = color;
    color = float3(0.0);
    color += (((_1255.u_ambient_color.xyz * _1255.u_ambient_color.w) * surface.albedo) * surface.ao);
    float3 R = reflect(-V, N);
    bool _2699;
    if (lit)
    {
        _2699 = optical.y > 0.0;
    }
    else
    {
        _2699 = lit;
    }
    if (_2699)
    {
        float3 bent = V - (gsBrushT * dot(gsBrushT, V));
        float weight = optical.y * (1.0 - surface.roughness);
        if (dot(bent, bent) > 9.9999999747524270787835121154785e-07)
        {
            R = reflect(-V, fast::normalize(mix(N, fast::normalize(bent), float3(weight))));
        }
    }
    float param_35 = fast::max(dot(coatN, V), 0.0);
    float3 param_36 = float3(0.039999999105930328369140625);
    float coatF = coat * gsFresnelSchlick(param_35, param_36).x;
    bool _2746 = eta == 1.0;
    bool _2752;
    if (_2746)
    {
        _2752 = surface.metallic == 0.0;
    }
    else
    {
        _2752 = _2746;
    }
    bool indexMatched = _2752;
    float NoV = fast::max(dot(N, V), 9.9999997473787516355514526367188e-06);
    if (_864.u_ibl_params.x > 0.5)
    {
        float3 irradiance;
        float3 prefiltered;
        float2 brdf;
        if (_864.u_ibl_params.z > 1.5)
        {
            irradiance = u_irradiance_map.sample(u_irradiance_mapSmplr, N).xyz;
            float mip_levels = fast::max(_864.u_ibl_params.y, 1.0);
            float lod = surface.roughness * (mip_levels - 1.0);
            prefiltered = u_prefilter_map.sample(u_prefilter_mapSmplr, R, level(lod)).xyz;
            brdf = u_brdf_lut.sample(u_brdf_lutSmplr, float2(NoV, surface.roughness)).xy;
        }
        else
        {
            float3 param_37 = N;
            irradiance = gsProceduralSky(param_37, _864);
            float3 param_38 = R;
            prefiltered = gsProceduralSky(param_38, _864);
            float param_39 = NoV;
            float param_40 = surface.roughness;
            brdf = gsEnvBRDFApprox(param_39, param_40);
        }
        if (indexMatched)
        {
            color += (((irradiance * surface.albedo) * surface.ao) * _864.u_env_params.x);
        }
        else
        {
            PbrSurface param_41 = surface;
            float3 param_42 = irradiance;
            float3 param_43 = prefiltered;
            float2 param_44 = brdf;
            color += (gsEvaluateIBL(param_41, param_42, param_43, param_44) * _864.u_env_params.x);
        }
    }
    if (transmission > 0.0)
    {
        float3 _2852;
        if (indexMatched)
        {
            _2852 = float3(0.0);
        }
        else
        {
            float param_45 = NoV;
            float3 param_46 = surface.F0;
            _2852 = gsFresnelSchlick(param_45, param_46);
        }
        float3 fresnel = _2852;
        float3 through = (((float3(1.0) - fresnel) * (1.0 - surface.metallic)) * transmission) * base_color.xyz;
        float coverage = (alpha_mode == 2) ? alpha : 1.0;
        float3 param_47 = through;
        float param_48 = gsLuminance(param_47);
        alpha = coverage * (1.0 - (gsSaturate(param_48) * (1.0 - coatF)));
    }
    color = direct + ((color + surface.emissive) * (1.0 - coatF));
    bool _2901 = coat > 0.0;
    bool _2907;
    if (_2901)
    {
        _2907 = _864.u_ibl_params.x > 0.5;
    }
    else
    {
        _2907 = _2901;
    }
    if (_2907)
    {
        float r = fast::max(lobes.z, 0.04500000178813934326171875);
        float3 coatR = reflect(-V, coatN);
        float3 _2923;
        if (_864.u_ibl_params.z > 1.5)
        {
            _2923 = u_prefilter_map.sample(u_prefilter_mapSmplr, coatR, level(r * fast::max(_864.u_ibl_params.y - 1.0, 0.0))).xyz;
        }
        else
        {
            float3 param_49 = coatR;
            _2923 = gsProceduralSky(param_49, _864);
        }
        float3 env = _2923;
        float param_50 = fast::max(dot(coatN, V), 9.9999997473787516355514526367188e-06);
        float param_51 = r;
        float2 ab = gsEnvBRDFApprox(param_50, param_51);
        color += ((((env * coat) * ((0.039999999105930328369140625 * ab.x) + ab.y)) * surface.ao) * _864.u_env_params.x);
    }
    if ((transmission > 0.0) && (alpha_mode == 2))
    {
        color *= base_color.w;
    }
    bool _2981 = _1255.u_shadow_options.w > 0.5;
    bool _2987;
    if (_2981)
    {
        _2987 = _1255.u_shadow_params.x > 0.5;
    }
    else
    {
        _2987 = _2981;
    }
    if (_2987)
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
        float3 param_52 = color;
        color = mix(color, cascade_tint * fast::max(gsLuminance(param_52) + 0.3499999940395355224609375, 0.4000000059604644775390625), float3(0.4199999868869781494140625));
    }
    if (_1255.u_light_count_params.w > 0.5)
    {
        float heat = fast::clamp(float(tile_local_count) / 10.0, 0.0, 1.0);
        float param_53 = heat;
        float3 heat_col = gsHeatmapColor(param_53);
        bool _3049 = fp_tile_fract.x < 0.0500000007450580596923828125;
        bool _3056;
        if (!_3049)
        {
            _3056 = fp_tile_fract.y < 0.0500000007450580596923828125;
        }
        else
        {
            _3056 = _3049;
        }
        float edge = _3056 ? 0.180000007152557373046875 : 0.0;
        color = mix(color, (heat_col * 1.14999997615814208984375) + float3(edge), float3(0.579999983310699462890625));
    }
    int meshlet_debug = int(in.v_meshlet_info.z + 0.5);
    if (meshlet_debug == 1)
    {
        float param_54 = in.v_meshlet_info.x;
        float3 cluster = gsMeshletClusterColor(param_54);
        float ndv = fast::clamp(abs(dot(N, V)), 0.0, 1.0);
        float shade = 0.319999992847442626953125 + (0.680000007152557373046875 * ((0.550000011920928955078125 * ndv) + (0.449999988079071044921875 * fast::max(dot(N, float3(0.4580879509449005126953125, 0.814378559589385986328125, 0.3562906086444854736328125)), 0.0))));
        color = (cluster * shade) * 1.14999997615814208984375;
    }
    else
    {
        if (meshlet_debug == 2)
        {
            float cone_valid = in.v_meshlet_info.y;
            float cone_ratio = in.v_meshlet_info.w;
            float3 heat_1;
            if (cone_valid < 0.5)
            {
                float3 param_55 = float3(0.3400000035762786865234375, 0.560000002384185791015625, 0.839999973773956298828125);
                heat_1 = gsSrgbToLinear(param_55);
            }
            else
            {
                if (cone_ratio >= 1.0)
                {
                    float3 param_56 = float3(0.980000019073486328125, 0.07999999821186065673828125, 0.100000001490116119384765625);
                    heat_1 = gsSrgbToLinear(param_56) * 1.2000000476837158203125;
                }
                else
                {
                    float r_1 = fast::clamp(cone_ratio, 0.0, 1.0);
                    float3 c_front = float3(0.07999999821186065673828125, 0.7599999904632568359375, 0.2199999988079071044921875);
                    float3 c_mid = float3(0.980000019073486328125, 0.800000011920928955078125, 0.07999999821186065673828125);
                    float3 c_edge = float3(0.980000019073486328125, 0.36000001430511474609375, 0.0500000007450580596923828125);
                    float3 _3158;
                    if (r_1 < 0.550000011920928955078125)
                    {
                        _3158 = mix(c_front, c_mid, float3(r_1 / 0.550000011920928955078125));
                    }
                    else
                    {
                        _3158 = mix(c_mid, c_edge, float3((r_1 - 0.550000011920928955078125) / 0.449999988079071044921875));
                    }
                    float3 srgb_heat = _3158;
                    float3 param_57 = srgb_heat;
                    heat_1 = gsSrgbToLinear(param_57);
                }
            }
            float ndv_1 = fast::clamp(abs(dot(N, V)), 0.0, 1.0);
            float shade_1 = 0.4799999892711639404296875 + (0.519999980926513671875 * ((0.550000011920928955078125 * ndv_1) + (0.449999988079071044921875 * fast::max(dot(N, float3(0.4580879509449005126953125, 0.814378559589385986328125, 0.3562906086444854736328125)), 0.0))));
            color = heat_1 * shade_1;
        }
    }
    out.out_color = float4(fast::max(color, float3(0.0)), alpha);
    return out;
}
