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

struct SurfaceFx
{
    float4 u_fx;
    float4 u_shape;
    float4 u_edge;
    float4 u_depth_coeff;
    float4 u_target;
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
    float3 v_local [[user(locn5)]];
};

static inline __attribute__((always_inline))
void gsApplyGraph(thread const float3& N, thread const float3& V, thread float3& base, thread float3& emission, thread float& roughness, thread float& metallic, constant Material& _899, thread float2& v_uv0, constant PerFrame& _1065, thread float3& v_world_position)
{
    spvUnsafeArray<float3, 25> r;
    r[0] = float3(0.0);
    float3 previous = float3(0.0);
    float3 _927;
    float3 _944;
    for (int i = 0; i < 24; i++)
    {
        float4 word = _899.u_graph_code[i];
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
                _927 = previous;
            }
            else
            {
                _927 = r[int(word.y)];
            }
            float3 a = _927;
            if (int(word.z) == i)
            {
                _944 = previous;
            }
            else
            {
                _944 = r[int(word.z)];
            }
            float3 b = _944;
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
                    value = float3(_1065.u_frame_params.x);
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
    int4 dst = int4(_899.u_graph_outputs);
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
float gsEyeDistance(thread const float& z, thread const float4& coeff)
{
    return (-((z * coeff.x) + coeff.y)) / ((z * coeff.z) + coeff.w);
}

static inline __attribute__((always_inline))
float gsDepthFade(thread const float& scene, thread const float& fragment0, thread const float& _distance, thread const float4& coeff)
{
    if (scene >= 1.0)
    {
        return 1.0;
    }
    if (_distance <= 0.0)
    {
        return float(scene >= fragment0);
    }
    float param = scene;
    float4 param_1 = coeff;
    float param_2 = fragment0;
    float4 param_3 = coeff;
    return fast::clamp((gsEyeDistance(param, param_1) - gsEyeDistance(param_2, param_3)) / _distance, 0.0, 1.0);
}

static inline __attribute__((always_inline))
float3 gsFxPosition(thread const float3& localPos, constant SurfaceFx& _2208)
{
    return (localPos * _2208.u_shape.x) + (float3(0.37000000476837158203125, -1.0, 0.2899999916553497314453125) * (_2208.u_target.w * _2208.u_shape.y));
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
float gsFxEdge(thread const float& field, constant SurfaceFx& _2208)
{
    float delta = field - _2208.u_fx.y;
    bool _2229 = delta < 0.0;
    bool _2236;
    if (!_2229)
    {
        _2236 = _2208.u_fx.y >= 1.0;
    }
    else
    {
        _2236 = _2229;
    }
    if (_2236)
    {
        discard_fragment();
    }
    float _2243;
    if (_2208.u_shape.z > 0.0)
    {
        _2243 = 1.0 - smoothstep(0.0, _2208.u_shape.z, delta);
    }
    else
    {
        _2243 = 0.0;
    }
    return _2243;
}

static inline __attribute__((always_inline))
float4 gsSurfaceEffect(thread const float4& base, thread const float3& normal, thread const float3& localPos, thread const float3& worldPos, constant PerFrame& _1065, texture2d<float> u_background, sampler u_backgroundSmplr, thread float4& gl_FragCoord, constant SurfaceFx& _2208, texture2d<float> u_scene_depth, sampler u_scene_depthSmplr)
{
    float2 screen = gl_FragCoord.xy * _2208.u_target.xy;
    float coverage = 1.0;
    if (_2208.u_fx.w > 0.0)
    {
        float z = u_scene_depth.sample(u_scene_depthSmplr, screen, level(0.0)).x;
        float param = z;
        float param_1 = gl_FragCoord.z;
        float param_2 = _2208.u_fx.w;
        float4 param_3 = _2208.u_depth_coeff;
        coverage = gsDepthFade(param, param_1, param_2, param_3);
    }
    bool _2287 = coverage <= 0.0;
    bool _2294;
    if (!_2287)
    {
        _2294 = _2208.u_fx.y >= 1.0;
    }
    else
    {
        _2294 = _2287;
    }
    if (_2294)
    {
        discard_fragment();
    }
    float3 param_4 = localPos;
    float3 p = gsFxPosition(param_4, _2208);
    float _noise = 0.5;
    bool _2305 = _2208.u_fx.x > 0.0;
    bool _2312;
    if (!_2305)
    {
        _2312 = _2208.u_fx.y > 0.0;
    }
    else
    {
        _2312 = _2305;
    }
    if (_2312)
    {
        float3 param_5 = p;
        _noise = gsFxNoise(param_5);
    }
    float edge = 0.0;
    if (_2208.u_fx.y > 0.0)
    {
        float param_6 = _noise;
        float _2326 = gsFxEdge(param_6, _2208);
        edge = _2326;
    }
    float rim = 0.0;
    if (_2208.u_fx.z > 0.0)
    {
        float3 _2338;
        if (abs(_1065.u_projection[3].w) > 0.5)
        {
            _2338 = _1065.u_inv_view[2].xyz;
        }
        else
        {
            _2338 = fast::normalize(_1065.u_camera_position.xyz - worldPos);
        }
        float3 view = _2338;
        rim = _2208.u_fx.z * powr(1.0 - fast::clamp(abs(dot(normal, view)), 0.0, 1.0), _2208.u_shape.w);
    }
    float3 color = base.xyz;
    float alpha = base.w;
    if (_2208.u_fx.x > 0.0)
    {
        float3 param_7 = p + float3(17.1000003814697265625, 8.3999996185302734375, 11.69999980926513671875);
        float2 field = float2(_noise, gsFxNoise(param_7)) - float2(0.5);
        float2 shift = ((field + (float3x3(_1065.u_view[0].xyz, _1065.u_view[1].xyz, _1065.u_view[2].xyz) * normal).xy) * _2208.u_fx.x) * float2(_2208.u_target.z, 1.0);
        float2 margin = fast::min(screen, float2(1.0) - screen);
        shift *= smoothstep(0.0, _2208.u_fx.x * 1.5, fast::min(margin.x, margin.y));
        float3 warped = u_background.sample(u_backgroundSmplr, fast::clamp(screen + shift, float2(0.0), float2(1.0)), level(0.0)).xyz;
        color = mix(base.xyz, warped, float3((1.0 - base.w) + (base.w * fast::min(0.75, _2208.u_fx.x * 16.0))));
        alpha = 1.0;
    }
    return float4(color + (_2208.u_edge.xyz * (edge + rim)), alpha * coverage);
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
void gsGatherPhysical(thread const float3& N, thread const float3& V, constant Material& _899, thread float2& v_uv0, thread float4& gsExt, thread float4& gsOptical, thread float4& gsSheen, thread float3& gsCoatN, texture2d<float> u_surface_map, sampler u_surface_mapSmplr, thread float2& v_uv1, texture2d<float> u_sheen_map, sampler u_sheen_mapSmplr, thread float3& v_normal, thread float4& v_tangent, texture2d<float> u_coat_normal, sampler u_coat_normalSmplr, texture2d<float> u_anisotropy_map, sampler u_anisotropy_mapSmplr)
{
    int flags = int(_899.u_map_params.x);
    int uv = int(_899.u_map_params.y);
    gsExt = _899.u_material_extra;
    gsOptical = _899.u_material_color2;
    gsSheen = _899.u_sheen;
    gsCoatN = N;
    if ((flags & 1) != 0)
    {
        float4 mask = u_surface_map.sample(u_surface_mapSmplr, select(v_uv0, v_uv1, bool2((uv & 15) == 15)));
        bool _1296 = (uv & 15) != 0;
        bool _1302;
        if (_1296)
        {
            _1302 = (uv & 15) != 15;
        }
        else
        {
            _1302 = _1296;
        }
        if (_1302)
        {
            float4 other = u_surface_map.sample(u_surface_mapSmplr, v_uv1);
            mask = select(mask, other, (int4(uv) & int4(1, 2, 4, 8)) != int4(0));
        }
        float4 _1321 = gsExt;
        float3 _1323 = _1321.yzw * mask.xyz;
        gsExt.y = _1323.x;
        gsExt.z = _1323.y;
        gsExt.w = _1323.z;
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
        float3 _1421 = map;
        float2 _1423 = _1421.xy * _899.u_map_params.z;
        map.x = _1423.x;
        map.y = _1423.y;
        gsCoatN = fast::normalize(float3x3(float3(t), float3(b), float3(n)) * map);
        bool _1450 = _899.u_material_params1.z > 0.5;
        bool _1457;
        if (_1450)
        {
            _1457 = dot(gsCoatN, V) < 0.0;
        }
        else
        {
            _1457 = _1450;
        }
        if (_1457)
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
float gsShadowSplit(thread const int& c, constant Lights& _2483)
{
    if (c == 0)
    {
        return _2483.u_shadow_splits.x;
    }
    if (c == 1)
    {
        return _2483.u_shadow_splits.y;
    }
    if (c == 2)
    {
        return _2483.u_shadow_splits.z;
    }
    return _2483.u_shadow_splits.w;
}

static inline __attribute__((always_inline))
float gsShadowScale(thread const int& c, constant Lights& _2483)
{
    if (c == 0)
    {
        return _2483.u_shadow_cascade_scales.x;
    }
    if (c == 1)
    {
        return _2483.u_shadow_cascade_scales.y;
    }
    if (c == 2)
    {
        return _2483.u_shadow_cascade_scales.z;
    }
    return _2483.u_shadow_cascade_scales.w;
}

static inline __attribute__((always_inline))
float4x4 gsShadowMatrix(thread const int& c, constant Lights& _2483)
{
    if (c == 0)
    {
        return _2483.u_shadow_matrices[0];
    }
    if (c == 1)
    {
        return _2483.u_shadow_matrices[1];
    }
    if (c == 2)
    {
        return _2483.u_shadow_matrices[2];
    }
    return _2483.u_shadow_matrices[3];
}

static inline __attribute__((always_inline))
float gsSampleCascadeShadow(thread const int& c, thread const int& cascade_count, thread const float3& world_pos, thread const float3& N, thread const float3& L, constant PerFrame& _1065, thread float4& gl_FragCoord, constant Lights& _2483, texture2d<float> u_shadow_map, sampler u_shadow_mapSmplr)
{
    int param = c;
    float scale = fast::max(gsShadowScale(param, _2483), 1.0);
    float NoL = fast::clamp(dot(N, L), 0.0, 1.0);
    float normal_bias = (_2483.u_shadow_params.w * scale) * (1.0 - (0.449999988079071044921875 * NoL));
    float slope_bias = (_2483.u_shadow_params.z * mix(2.5, 1.0, NoL)) * sqrt(scale);
    float3 biased_pos = world_pos + (N * normal_bias);
    int param_1 = c;
    float4 lp = gsShadowMatrix(param_1, _2483) * float4(biased_pos, 1.0);
    if (abs(lp.w) < 9.9999999747524270787835121154785e-07)
    {
        return 1.0;
    }
    float3 proj = lp.xyz / float3(lp.w);
    float _2619;
    if (_1065.u_backend_params.y > 0.5)
    {
        _2619 = proj.z;
    }
    else
    {
        _2619 = (proj.z * 0.5) + 0.5;
    }
    float current_depth = _2619;
    float2 tile_uv = (proj.xy * 0.5) + float2(0.5);
    bool _2638 = tile_uv.x <= 0.0;
    bool _2645;
    if (!_2638)
    {
        _2645 = tile_uv.x >= 1.0;
    }
    else
    {
        _2645 = _2638;
    }
    bool _2652;
    if (!_2645)
    {
        _2652 = tile_uv.y <= 0.0;
    }
    else
    {
        _2652 = _2645;
    }
    bool _2659;
    if (!_2652)
    {
        _2659 = tile_uv.y >= 1.0;
    }
    else
    {
        _2659 = _2652;
    }
    if ((_2659 || (current_depth <= 0.0)) || (current_depth >= 1.0))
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
    float atlas_texel = _2483.u_shadow_params.y;
    float2 atlas_uv = tile_origin + (tile_uv * tile_scale);
    float2 uv_min = tile_origin + float2(atlas_texel * 1.5);
    float2 uv_max = (tile_origin + float2(tile_scale)) - float2(atlas_texel * 1.5);
    float ign = fract(52.98291778564453125 * fract(dot(gl_FragCoord.xy, float2(0.067110560834407806396484375, 0.005837149918079376220703125))));
    float angle0 = ign * 6.283185482025146484375;
    float radius = fast::max(_2483.u_shadow_options.x, 0.0) * atlas_texel;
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
float gsShadowFactor(thread const float3& world_pos, thread const float3& N, thread const float3& L, thread int& out_cascade, constant PerFrame& _1065, thread float4& gl_FragCoord, constant Lights& _2483, texture2d<float> u_shadow_map, sampler u_shadow_mapSmplr)
{
    out_cascade = -1;
    if (_2483.u_shadow_params.x < 0.5)
    {
        return 1.0;
    }
    int cascade_count = clamp(int(_2483.u_shadow_options.z + 0.5), 1, 4);
    float view_z = -(_1065.u_view * float4(world_pos, 1.0)).z;
    int param = cascade_count - 1;
    float max_dist = gsShadowSplit(param, _2483);
    if ((view_z <= 0.0) || (view_z > max_dist))
    {
        return 1.0;
    }
    int c = cascade_count - 1;
    if (view_z <= _2483.u_shadow_splits.x)
    {
        c = 0;
    }
    else
    {
        bool _2843 = cascade_count > 1;
        bool _2850;
        if (_2843)
        {
            _2850 = view_z <= _2483.u_shadow_splits.y;
        }
        else
        {
            _2850 = _2843;
        }
        if (_2850)
        {
            c = 1;
        }
        else
        {
            bool _2855 = cascade_count > 2;
            bool _2862;
            if (_2855)
            {
                _2862 = view_z <= _2483.u_shadow_splits.z;
            }
            else
            {
                _2862 = _2855;
            }
            if (_2862)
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
    float shadow = gsSampleCascadeShadow(param_1, param_2, param_3, param_4, param_5, _1065, gl_FragCoord, _2483, u_shadow_map, u_shadow_mapSmplr);
    if ((c + 1) < cascade_count)
    {
        int param_6 = c;
        float split_far = gsShadowSplit(param_6, _2483);
        float _2891;
        if (c == 0)
        {
            _2891 = 0.0;
        }
        else
        {
            int param_7 = c - 1;
            _2891 = gsShadowSplit(param_7, _2483);
        }
        float split_near = _2891;
        float blend_band = fast::max((split_far - split_near) * 0.119999997317790985107421875, 0.25);
        if (view_z > (split_far - blend_band))
        {
            float t = fast::clamp((view_z - (split_far - blend_band)) / blend_band, 0.0, 1.0);
            int param_8 = c + 1;
            int param_9 = cascade_count;
            float3 param_10 = world_pos;
            float3 param_11 = N;
            float3 param_12 = L;
            float next_shadow = gsSampleCascadeShadow(param_8, param_9, param_10, param_11, param_12, _1065, gl_FragCoord, _2483, u_shadow_map, u_shadow_mapSmplr);
            shadow = mix(shadow, next_shadow, t);
        }
    }
    float dist_fade = 1.0 - smoothstep(max_dist * 0.87999999523162841796875, max_dist, view_z);
    float strength = fast::clamp(_2483.u_shadow_options.y, 0.0, 1.0);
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
float3 gsLayeredLight(thread const PbrSurface& s, thread const float3& L, thread const float3& radiance, thread float4& ext, thread float4& optical, thread float3& gsBrushT, thread float4& gsExt, thread float4& gsOptical, thread float4& gsSheen, thread float3& gsCoatN)
{
    if (s.shading_mode > 1)
    {
        PbrSurface param = s;
        float3 param_1 = L;
        float3 param_2 = radiance;
        float4 param_3 = ext;
        float4 param_4 = optical;
        return gsEvaluateDirectLight(param, param_1, param_2, param_3, param_4);
    }
    bool _1624 = optical.x == 1.0;
    bool _1630;
    if (_1624)
    {
        _1630 = s.metallic == 0.0;
    }
    else
    {
        _1630 = _1624;
    }
    bool matched = _1630;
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
    float strength = fast::max(fast::max(gsSheen.x, gsSheen.y), gsSheen.z);
    if (strength > 0.0)
    {
        float param_19 = nh;
        float param_20 = gsSheen.w;
        float D = gsDistributionCharlie(param_19, param_20);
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
    float param_21 = vh;
    float3 param_22 = float3(0.039999999105930328369140625);
    float Fcoat = ext.y * gsFresnelSchlick(param_21, param_22).x;
    float param_23 = nh;
    float param_24 = r;
    float param_25 = nv;
    float param_26 = nl;
    float param_27 = r;
    float coat = (gsDistributionGGX(param_23, param_24) * gsGeometrySmith(param_25, param_26, param_27)) / fast::max(4.0 * nv, 9.9999997473787516355514526367188e-06);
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
float3 gsEvaluateLocalLight(thread const int& idx, thread const PbrSurface& surface, thread const float3& world_pos, thread float3& gsBrushT, constant Material& _899, thread float4& gsExt, thread float4& gsOptical, thread float4& gsSheen, thread float3& gsCoatN, constant Lights& _2483)
{
    int safe_idx = clamp(idx, 0, 127);
    GpuLight_1 light;
    light.position_range = _2483.u_lights[safe_idx].position_range;
    light.direction_cone = _2483.u_lights[safe_idx].direction_cone;
    light.color_intensity = _2483.u_lights[safe_idx].color_intensity;
    light.type_params = _2483.u_lights[safe_idx].type_params;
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
    float4 param_9 = _899.u_material_extra;
    float4 param_10 = _899.u_material_color2;
    float3 _3067 = gsLayeredLight(param_6, param_7, param_8, param_9, param_10, gsBrushT, gsExt, gsOptical, gsSheen, gsCoatN);
    return _3067;
}

static inline __attribute__((always_inline))
float3 gsProceduralSky(thread const float3& dir, constant Environment& _1168)
{
    float param = (dir.y * 0.5) + 0.5;
    float t = gsSaturate(param);
    float3 sky = mix(_1168.u_ground_tint.xyz, _1168.u_sky_tint.xyz, float3(t));
    float param_1 = dot(fast::normalize(dir), float3(0.51214754581451416015625, 0.76822125911712646484375, 0.384110629558563232421875));
    float sun = powr(gsSaturate(param_1), 256.0);
    return (sky * _1168.u_env_params.x) + float3(sun * 8.0);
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
float3 gsRefractedColor(thread const float3& position, thread const float3& N, thread const float3& V, thread const float& ior, thread const float& roughness, thread const float& thickness, constant PerFrame& _1065, texture2d<float> u_background, sampler u_backgroundSmplr, thread float4& gl_FragCoord)
{
    float2 size = float2(int2(u_background.get_width(), u_background.get_height()));
    float2 uv = gl_FragCoord.xy / size;
    if (thickness > 0.0)
    {
        float3 ray = refract(-V, N, 1.0 / ior);
        float4 start = _1065.u_view_projection * float4(position, 1.0);
        float4 endPos = _1065.u_view_projection * float4(position + (ray * thickness), 1.0);
        bool _1902 = start.w > 9.9999997473787516355514526367188e-06;
        bool _1908;
        if (_1902)
        {
            _1908 = endPos.w > 9.9999997473787516355514526367188e-06;
        }
        else
        {
            _1908 = _1902;
        }
        if (_1908)
        {
            float2 shift = ((((endPos.xy / float2(endPos.w)) - (start.xy / float2(start.w))) * 0.5) * _1065.u_viewport_params.xy) / size;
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

fragment main0_out main0(main0_in in [[stage_in]], constant PerFrame& _1065 [[buffer(0)]], constant Lights& _2483 [[buffer(1)]], constant Environment& _1168 [[buffer(2)]], constant Material& _899 [[buffer(8)]], constant SurfaceFx& _2208 [[buffer(17)]], texture2d<float> u_sheen_map [[texture(0)]], texture2d<float> u_coat_normal [[texture(1)]], texture2d<float> u_anisotropy_map [[texture(2)]], texturecube<float> u_irradiance_map [[texture(3)]], texturecube<float> u_prefilter_map [[texture(4)]], texture2d<float> u_brdf_lut [[texture(5)]], texture2d<float> u_light_grid [[texture(6)]], texture2d<float> u_shadow_map [[texture(7)]], texture2d<float> u_scene_depth [[texture(8)]], texture2d<float> u_base_color [[texture(9)]], texture2d<float> u_metallic_roughness [[texture(10)]], texture2d<float> u_normal [[texture(11)]], texture2d<float> u_occlusion [[texture(12)]], texture2d<float> u_emissive [[texture(13)]], texture2d<float> u_background [[texture(14)]], texture2d<float> u_surface_map [[texture(15)]], sampler u_sheen_mapSmplr [[sampler(0)]], sampler u_coat_normalSmplr [[sampler(1)]], sampler u_anisotropy_mapSmplr [[sampler(2)]], sampler u_irradiance_mapSmplr [[sampler(3)]], sampler u_prefilter_mapSmplr [[sampler(4)]], sampler u_brdf_lutSmplr [[sampler(5)]], sampler u_light_gridSmplr [[sampler(6)]], sampler u_shadow_mapSmplr [[sampler(7)]], sampler u_scene_depthSmplr [[sampler(8)]], sampler u_base_colorSmplr [[sampler(9)]], sampler u_metallic_roughnessSmplr [[sampler(10)]], sampler u_normalSmplr [[sampler(11)]], sampler u_occlusionSmplr [[sampler(12)]], sampler u_emissiveSmplr [[sampler(13)]], sampler u_backgroundSmplr [[sampler(14)]], sampler u_surface_mapSmplr [[sampler(15)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float3 gsBrushT = float3(1.0, 0.0, 0.0);
    float4 base_color = _899.u_base_color_factor;
    float4 gsExt;
    float4 gsOptical;
    float4 gsSheen;
    float3 gsCoatN;
    if (_899.u_texture_mask.x > 0.5)
    {
        if (_899.u_texture_mask.x > 1.5)
        {
            float2 sizePx = float2(int2(u_base_color.get_width(), u_base_color.get_height()));
            float2 uv = fract(in.v_uv0);
            float2 indexUV = (floor(uv * 64.0) + float2(0.5)) / sizePx;
            float4 page = floor((u_base_color.sample(u_base_colorSmplr, indexUV, level(0.0)) * 255.0) + float4(0.5));
            float2 localUV = fract(uv * page.z);
            float2 pixel = ((page.xy * 128.0) + float2(1.0, 65.0)) + (localUV * 126.0);
            float4 albedo = u_base_color.sample(u_base_colorSmplr, (pixel / sizePx), level(0.0));
            float4 _3197 = albedo;
            float4 _3202 = albedo;
            float4 _3215 = albedo;
            float3 _3218 = mix(_3197.xyz / float3(12.9200000762939453125), powr((_3202.xyz + float3(0.054999999701976776123046875)) / float3(1.05499994754791259765625), float3(2.400000095367431640625)), step(float3(0.040449999272823333740234375), _3215.xyz));
            albedo.x = _3218.x;
            albedo.y = _3218.y;
            albedo.z = _3218.z;
            if (page.w > 0.5)
            {
                float2 border = fast::min(localUV, float2(1.0) - localUV);
                float line = 1.0 - smoothstep(0.0030000000260770320892333984375, 0.01200000010430812835693359375, fast::min(border.x, border.y));
                float4 _3246 = albedo;
                float3 _3253 = mix(_3246.xyz, float3(1.0, 0.310000002384185791015625, 0.0199999995529651641845703125), float3(line));
                albedo.x = _3253.x;
                albedo.y = _3253.y;
                albedo.z = _3253.z;
            }
            base_color *= albedo;
        }
        else
        {
            base_color *= u_base_color.sample(u_base_colorSmplr, in.v_uv0);
        }
    }
    float metallic = _899.u_material_params0.x;
    float roughness = _899.u_material_params0.y;
    if (_899.u_texture_mask.y > 0.5)
    {
        float4 mr = u_metallic_roughness.sample(u_metallic_roughnessSmplr, in.v_uv0);
        metallic *= mr.z;
        roughness *= mr.y;
    }
    float occlusion = 1.0;
    if (_899.u_texture_mask.w > 0.5)
    {
        float ao = u_occlusion.sample(u_occlusionSmplr, in.v_uv0).x;
        occlusion = mix(1.0, ao, _899.u_material_params0.w);
    }
    float3 emissive = _899.u_emissive_factor.xyz * _899.u_emissive_factor.w;
    if (_899.u_material_extra.x > 0.5)
    {
        emissive *= u_emissive.sample(u_emissiveSmplr, in.v_uv0).xyz;
    }
    float alpha = base_color.w;
    int alpha_mode = int(_899.u_material_params1.y + 0.5);
    bool _3337 = alpha_mode == 1;
    bool _3344;
    if (_3337)
    {
        _3344 = alpha < _899.u_material_params1.x;
    }
    else
    {
        _3344 = _3337;
    }
    if (_3344)
    {
        discard_fragment();
    }
    float3 N = fast::normalize(in.v_normal);
    if (_899.u_texture_mask.z > 0.5)
    {
        float3 T = fast::normalize(in.v_tangent.xyz - (N * dot(N, in.v_tangent.xyz)));
        float3 B = cross(N, T) * in.v_tangent.w;
        float3 n_ts = (u_normal.sample(u_normalSmplr, in.v_uv0).xyz * 2.0) - float3(1.0);
        float3 _3385 = n_ts;
        float2 _3387 = _3385.xy * _899.u_material_params0.z;
        n_ts.x = _3387.x;
        n_ts.y = _3387.y;
        N = fast::normalize(float3x3(float3(T), float3(B), float3(N)) * n_ts);
    }
    float3 V = fast::normalize(_1065.u_camera_position.xyz - in.v_world_position);
    bool _3420 = _899.u_material_params1.z > 0.5;
    bool _3427;
    if (_3420)
    {
        _3427 = dot(N, V) < 0.0;
    }
    else
    {
        _3427 = _3420;
    }
    if (_3427)
    {
        N = -N;
    }
    float3 param = N;
    float3 param_1 = V;
    float3 param_2 = base_color.xyz;
    float3 param_3 = emissive;
    float param_4 = roughness;
    float param_5 = metallic;
    gsApplyGraph(param, param_1, param_2, param_3, param_4, param_5, _899, in.v_uv0, _1065, in.v_world_position);
    base_color.x = param_2.x;
    base_color.y = param_2.y;
    base_color.z = param_2.z;
    emissive = param_3;
    roughness = param_4;
    metallic = param_5;
    int shading_model = int(_899.u_material_params1.w + 0.5);
    if (shading_model == 2)
    {
        out.out_color = float4(fast::max((base_color.xyz * occlusion) + emissive, float3(0.0)), alpha);
        float4 param_6 = out.out_color;
        float3 param_7 = N;
        float3 param_8 = in.v_local;
        float3 param_9 = in.v_world_position;
        float4 _3488 = gsSurfaceEffect(param_6, param_7, param_8, param_9, _1065, u_background, u_backgroundSmplr, gl_FragCoord, _2208, u_scene_depth, u_scene_depthSmplr);
        out.out_color = _3488;
        return out;
    }
    float3 param_10 = N;
    float3 param_11 = V;
    float3 param_12 = base_color.xyz;
    float param_13 = metallic;
    float param_14 = roughness;
    float param_15 = occlusion;
    float3 param_16 = emissive;
    int param_17 = shading_model;
    PbrSurface surface = gsMakeSurface(param_10, param_11, param_12, param_13, param_14, param_15, param_16, param_17);
    if (shading_model > 1)
    {
        gsExt = _899.u_material_extra;
        gsOptical = _899.u_material_color2;
        gsCoatN = N;
        gsSheen = float4(0.0);
    }
    else
    {
        float3 param_18 = N;
        float3 param_19 = V;
        gsGatherPhysical(param_18, param_19, _899, in.v_uv0, gsExt, gsOptical, gsSheen, gsCoatN, u_surface_map, u_surface_mapSmplr, in.v_uv1, u_sheen_map, u_sheen_mapSmplr, in.v_normal, in.v_tangent, u_coat_normal, u_coat_normalSmplr, u_anisotropy_map, u_anisotropy_mapSmplr);
    }
    float4 optical = gsOptical;
    float4 lobes = gsExt;
    float3 coatN = gsCoatN;
    bool lit = (shading_model == 0) || (shading_model == 1);
    float _3539;
    if (lit)
    {
        _3539 = lobes.w;
    }
    else
    {
        _3539 = 0.0;
    }
    float transmission = _3539;
    float _3548;
    if (lit)
    {
        _3548 = lobes.y;
    }
    else
    {
        _3548 = 0.0;
    }
    float coat = _3548;
    float _3557;
    if (lit)
    {
        _3557 = optical.x;
    }
    else
    {
        _3557 = 1.5;
    }
    float eta = _3557;
    if (lit)
    {
        float f = (eta - 1.0) / (eta + 1.0);
        surface.F0 = mix(float3(f * f), surface.albedo, float3(surface.metallic));
        surface.albedo *= (1.0 - transmission);
        if (optical.y > 0.0)
        {
            float3 param_20 = N;
            float4 param_21 = in.v_tangent;
            float param_22 = optical.z;
            gsBrushT = gsTangent(param_20, param_21, param_22);
        }
    }
    float3 color = float3(0.0);
    int debug_cascade = -1;
    int tile_local_count = 0;
    float2 fp_tile_fract = float2(0.5);
    int total_lights = clamp(int(_2483.u_light_count_params.x + 0.5), 0, 128);
    int dir_lights = clamp(int(_2483.u_light_count_params.y + 0.5), 0, total_lights);
    bool _3624 = _2483.u_light_count_params.z > 0.5;
    bool _3630;
    if (_3624)
    {
        _3630 = _2483.u_fp_grid_params.y > 0.5;
    }
    else
    {
        _3630 = _3624;
    }
    bool _3636;
    if (_3630)
    {
        _3636 = _2483.u_fp_grid_params.z > 0.5;
    }
    else
    {
        _3636 = _3630;
    }
    bool use_fp = _3636;
    GpuLight_1 light;
    int param_26;
    for (int i = 0; i < 128; i++)
    {
        if (i >= dir_lights)
        {
            break;
        }
        light.position_range = _2483.u_lights[i].position_range;
        light.direction_cone = _2483.u_lights[i].direction_cone;
        light.color_intensity = _2483.u_lights[i].color_intensity;
        light.type_params = _2483.u_lights[i].type_params;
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
            float3 param_23 = in.v_world_position;
            float3 param_24 = N;
            float3 param_25 = L;
            float _3704 = gsShadowFactor(param_23, param_24, param_25, param_26, _1065, gl_FragCoord, _2483, u_shadow_map, u_shadow_mapSmplr);
            cascade_idx = param_26;
            shadow_factor = _3704;
            debug_cascade = cascade_idx;
        }
        PbrSurface param_27 = surface;
        float3 param_28 = L;
        float3 param_29 = radiance * shadow_factor;
        float4 param_30 = _899.u_material_extra;
        float4 param_31 = _899.u_material_color2;
        float3 _3721 = gsLayeredLight(param_27, param_28, param_29, param_30, param_31, gsBrushT, gsExt, gsOptical, gsSheen, gsCoatN);
        color += _3721;
    }
    if (total_lights > dir_lights)
    {
        if (use_fp)
        {
            float4 fp_clip = _1065.u_view_projection * float4(in.v_world_position, 1.0);
            float2 fp_uv = fast::clamp(((fp_clip.xy / float2(fast::max(abs(fp_clip.w), 9.9999997473787516355514526367188e-06))) * 0.5) + float2(0.5), float2(0.0), float2(0.999989986419677734375));
            float tile_size = fast::max(_2483.u_fp_grid_params.x, 1.0);
            float tiles_x = fast::max(_2483.u_fp_grid_params.y, 1.0);
            float tiles_y = fast::max(_2483.u_fp_grid_params.z, 1.0);
            float2 tile_f = (fp_uv * _1065.u_viewport_params.xy) / float2(tile_size);
            fp_tile_fract = fract(tile_f);
            int tx = clamp(int(floor(tile_f.x)), 0, int(tiles_x) - 1);
            int ty = clamp(int(floor(tile_f.y)), 0, int(tiles_y) - 1);
            float grid_w = tiles_x * 8.0;
            float v_coord = (float(ty) + 0.5) / tiles_y;
            float base_x = float(tx * 8);
            float4 header = u_light_grid.sample(u_light_gridSmplr, float2((base_x + 0.5) / grid_w, v_coord), level(0.0));
            tile_local_count = clamp(int((header.x * 255.0) + 0.5), 0, 31);
            float4 _3849;
            for (int k = 0; k < 8; k++)
            {
                int slot_base = k * 4;
                if (slot_base > tile_local_count)
                {
                    break;
                }
                if (k == 0)
                {
                    _3849 = header;
                }
                else
                {
                    _3849 = u_light_grid.sample(u_light_gridSmplr, float2(((base_x + float(k)) + 0.5) / grid_w, v_coord), level(0.0));
                }
                float4 pack = _3849;
                int idx0 = int((pack.x * 255.0) + 0.5);
                int idx1 = int((pack.y * 255.0) + 0.5);
                int idx2 = int((pack.z * 255.0) + 0.5);
                int idx3 = int((pack.w * 255.0) + 0.5);
                if ((k > 0) && (slot_base <= tile_local_count))
                {
                    int param_32 = idx0;
                    PbrSurface param_33 = surface;
                    float3 param_34 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_32, param_33, param_34, gsBrushT, _899, gsExt, gsOptical, gsSheen, gsCoatN, _2483);
                }
                if ((slot_base + 1) <= tile_local_count)
                {
                    int param_35 = idx1;
                    PbrSurface param_36 = surface;
                    float3 param_37 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_35, param_36, param_37, gsBrushT, _899, gsExt, gsOptical, gsSheen, gsCoatN, _2483);
                }
                if ((slot_base + 2) <= tile_local_count)
                {
                    int param_38 = idx2;
                    PbrSurface param_39 = surface;
                    float3 param_40 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_38, param_39, param_40, gsBrushT, _899, gsExt, gsOptical, gsSheen, gsCoatN, _2483);
                }
                if ((slot_base + 3) <= tile_local_count)
                {
                    int param_41 = idx3;
                    PbrSurface param_42 = surface;
                    float3 param_43 = in.v_world_position;
                    color += gsEvaluateLocalLight(param_41, param_42, param_43, gsBrushT, _899, gsExt, gsOptical, gsSheen, gsCoatN, _2483);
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
                int param_44 = idx;
                PbrSurface param_45 = surface;
                float3 param_46 = in.v_world_position;
                color += gsEvaluateLocalLight(param_44, param_45, param_46, gsBrushT, _899, gsExt, gsOptical, gsSheen, gsCoatN, _2483);
            }
            tile_local_count = total_lights - dir_lights;
        }
    }
    float3 direct = color;
    color = float3(0.0);
    color += (((_2483.u_ambient_color.xyz * _2483.u_ambient_color.w) * surface.albedo) * surface.ao);
    float3 R = reflect(-V, N);
    bool _4014;
    if (lit)
    {
        _4014 = optical.y > 0.0;
    }
    else
    {
        _4014 = lit;
    }
    if (_4014)
    {
        float3 bent = V - (gsBrushT * dot(gsBrushT, V));
        float weight = optical.y * (1.0 - surface.roughness);
        if (dot(bent, bent) > 9.9999999747524270787835121154785e-07)
        {
            R = reflect(-V, fast::normalize(mix(N, fast::normalize(bent), float3(weight))));
        }
    }
    float param_47 = fast::max(dot(coatN, V), 0.0);
    float3 param_48 = float3(0.039999999105930328369140625);
    float coatF = coat * gsFresnelSchlick(param_47, param_48).x;
    bool _4061 = eta == 1.0;
    bool _4067;
    if (_4061)
    {
        _4067 = surface.metallic == 0.0;
    }
    else
    {
        _4067 = _4061;
    }
    bool indexMatched = _4067;
    float NoV = fast::max(dot(N, V), 9.9999997473787516355514526367188e-06);
    if (_1168.u_ibl_params.x > 0.5)
    {
        float3 irradiance;
        float3 prefiltered;
        float2 brdf;
        if (_1168.u_ibl_params.z > 1.5)
        {
            irradiance = u_irradiance_map.sample(u_irradiance_mapSmplr, N).xyz;
            float mip_levels = fast::max(_1168.u_ibl_params.y, 1.0);
            float lod = surface.roughness * (mip_levels - 1.0);
            prefiltered = u_prefilter_map.sample(u_prefilter_mapSmplr, R, level(lod)).xyz;
            brdf = u_brdf_lut.sample(u_brdf_lutSmplr, float2(NoV, surface.roughness)).xy;
        }
        else
        {
            float3 param_49 = N;
            irradiance = gsProceduralSky(param_49, _1168);
            float3 param_50 = R;
            prefiltered = gsProceduralSky(param_50, _1168);
            float param_51 = NoV;
            float param_52 = surface.roughness;
            brdf = gsEnvBRDFApprox(param_51, param_52);
        }
        if (indexMatched)
        {
            color += (((irradiance * surface.albedo) * surface.ao) * _1168.u_env_params.x);
        }
        else
        {
            PbrSurface param_53 = surface;
            float3 param_54 = irradiance;
            float3 param_55 = prefiltered;
            float2 param_56 = brdf;
            color += (gsEvaluateIBL(param_53, param_54, param_55, param_56) * _1168.u_env_params.x);
        }
        float rim = powr(1.0 - fast::min(NoV, 1.0), 3.0);
        color += (((((gsSheen.xyz * irradiance) * rim) * (0.25 + (0.5 * gsSheen.w))) * surface.ao) * _1168.u_env_params.x);
    }
    if (transmission > 0.0)
    {
        float3 _4191;
        if (indexMatched)
        {
            _4191 = float3(0.0);
        }
        else
        {
            float param_57 = NoV;
            float3 param_58 = surface.F0;
            _4191 = gsFresnelSchlick(param_57, param_58);
        }
        float3 fresnel = _4191;
        float3 through = (((float3(1.0) - fresnel) * (1.0 - surface.metallic)) * transmission) * base_color.xyz;
        bool _4217 = _899.u_attenuation.w > 0.0;
        bool _4223;
        if (_4217)
        {
            _4223 = optical.w > 0.0;
        }
        else
        {
            _4223 = _4217;
        }
        if (_4223)
        {
            through *= powr(fast::clamp(_899.u_attenuation.xyz, float3(9.9999999747524270787835121154785e-07), float3(1.0)), float3(optical.w / _899.u_attenuation.w));
        }
        if (_899.u_map_params.w > 0.5)
        {
            float3 param_59 = in.v_world_position;
            float3 param_60 = N;
            float3 param_61 = V;
            float param_62 = eta;
            float param_63 = surface.roughness;
            float param_64 = optical.w;
            color += (through * gsRefractedColor(param_59, param_60, param_61, param_62, param_63, param_64, _1065, u_background, u_backgroundSmplr, gl_FragCoord));
            if (alpha_mode != 2)
            {
                alpha = 1.0;
            }
        }
        else
        {
            float coverage = (alpha_mode == 2) ? alpha : 1.0;
            float3 param_65 = through;
            float param_66 = gsLuminance(param_65);
            alpha = coverage * (1.0 - (gsSaturate(param_66) * (1.0 - coatF)));
        }
    }
    color = direct + ((color + surface.emissive) * (1.0 - coatF));
    bool _4295 = coat > 0.0;
    bool _4301;
    if (_4295)
    {
        _4301 = _1168.u_ibl_params.x > 0.5;
    }
    else
    {
        _4301 = _4295;
    }
    if (_4301)
    {
        float r = fast::max(lobes.z, 0.04500000178813934326171875);
        float3 coatR = reflect(-V, coatN);
        float3 _4317;
        if (_1168.u_ibl_params.z > 1.5)
        {
            _4317 = u_prefilter_map.sample(u_prefilter_mapSmplr, coatR, level(r * fast::max(_1168.u_ibl_params.y - 1.0, 0.0))).xyz;
        }
        else
        {
            float3 param_67 = coatR;
            _4317 = gsProceduralSky(param_67, _1168);
        }
        float3 env = _4317;
        float param_68 = fast::max(dot(coatN, V), 9.9999997473787516355514526367188e-06);
        float param_69 = r;
        float2 ab = gsEnvBRDFApprox(param_68, param_69);
        color += ((((env * coat) * ((0.039999999105930328369140625 * ab.x) + ab.y)) * surface.ao) * _1168.u_env_params.x);
    }
    if (((_899.u_map_params.w < 0.5) && (transmission > 0.0)) && (alpha_mode == 2))
    {
        color *= base_color.w;
    }
    bool _4379 = _2483.u_shadow_options.w > 0.5;
    bool _4385;
    if (_4379)
    {
        _4385 = _2483.u_shadow_params.x > 0.5;
    }
    else
    {
        _4385 = _4379;
    }
    if (_4385)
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
        float3 param_70 = color;
        color = mix(color, cascade_tint * fast::max(gsLuminance(param_70) + 0.3499999940395355224609375, 0.4000000059604644775390625), float3(0.4199999868869781494140625));
    }
    if (_2483.u_light_count_params.w > 0.5)
    {
        float heat = fast::clamp(float(tile_local_count) / 10.0, 0.0, 1.0);
        float param_71 = heat;
        float3 heat_col = gsHeatmapColor(param_71);
        bool _4447 = fp_tile_fract.x < 0.0500000007450580596923828125;
        bool _4454;
        if (!_4447)
        {
            _4454 = fp_tile_fract.y < 0.0500000007450580596923828125;
        }
        else
        {
            _4454 = _4447;
        }
        float edge = _4454 ? 0.180000007152557373046875 : 0.0;
        color = mix(color, (heat_col * 1.14999997615814208984375) + float3(edge), float3(0.579999983310699462890625));
    }
    out.out_color = float4(fast::max(color, float3(0.0)), alpha);
    float4 param_72 = out.out_color;
    float3 param_73 = N;
    float3 param_74 = in.v_local;
    float3 param_75 = in.v_world_position;
    float4 _4481 = gsSurfaceEffect(param_72, param_73, param_74, param_75, _1065, u_background, u_backgroundSmplr, gl_FragCoord, _2208, u_scene_depth, u_scene_depthSmplr);
    out.out_color = _4481;
    return out;
}
