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

struct Environment
{
    float4 u_env_params;
    float4 u_ibl_params;
    float4 u_sky_tint;
    float4 u_ground_tint;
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
    float3 v_world [[user(locn0)]];
    float3 v_normal [[user(locn1)]];
    float3 v_local [[user(locn2)]];
    float2 v_uv [[user(locn3)]];
};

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
float3 gsFxPosition(thread const float3& localPos, constant SurfaceFx& _237)
{
    return (localPos * _237.u_shape.x) + (float3(0.37000000476837158203125, -1.0, 0.2899999916553497314453125) * (_237.u_target.w * _237.u_shape.y));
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
float gsFxEdge(thread const float& field, constant SurfaceFx& _237)
{
    float delta = field - _237.u_fx.y;
    bool _262 = delta < 0.0;
    bool _269;
    if (!_262)
    {
        _269 = _237.u_fx.y >= 1.0;
    }
    else
    {
        _269 = _262;
    }
    if (_269)
    {
        discard_fragment();
    }
    float _276;
    if (_237.u_shape.z > 0.0)
    {
        _276 = 1.0 - smoothstep(0.0, _237.u_shape.z, delta);
    }
    else
    {
        _276 = 0.0;
    }
    return _276;
}

static inline __attribute__((always_inline))
float4 gsSurfaceEffect(thread const float4& base, thread const float3& normal, thread const float3& localPos, thread const float3& worldPos, constant SurfaceFx& _237, thread float4& gl_FragCoord, texture2d<float> u_scene_depth, sampler u_scene_depthSmplr, constant PerFrame& _381, texture2d<float> u_background, sampler u_backgroundSmplr)
{
    float2 screen = gl_FragCoord.xy * _237.u_target.xy;
    float coverage = 1.0;
    if (_237.u_fx.w > 0.0)
    {
        float z = u_scene_depth.sample(u_scene_depthSmplr, screen, level(0.0)).x;
        float param = z;
        float param_1 = gl_FragCoord.z;
        float param_2 = _237.u_fx.w;
        float4 param_3 = _237.u_depth_coeff;
        coverage = gsDepthFade(param, param_1, param_2, param_3);
    }
    bool _330 = coverage <= 0.0;
    bool _337;
    if (!_330)
    {
        _337 = _237.u_fx.y >= 1.0;
    }
    else
    {
        _337 = _330;
    }
    if (_337)
    {
        discard_fragment();
    }
    float3 param_4 = localPos;
    float3 p = gsFxPosition(param_4, _237);
    float _noise = 0.5;
    bool _349 = _237.u_fx.x > 0.0;
    bool _356;
    if (!_349)
    {
        _356 = _237.u_fx.y > 0.0;
    }
    else
    {
        _356 = _349;
    }
    if (_356)
    {
        float3 param_5 = p;
        _noise = gsFxNoise(param_5);
    }
    float edge = 0.0;
    if (_237.u_fx.y > 0.0)
    {
        float param_6 = _noise;
        float _370 = gsFxEdge(param_6, _237);
        edge = _370;
    }
    float rim = 0.0;
    if (_237.u_fx.z > 0.0)
    {
        float3 _386;
        if (abs(_381.u_projection[3].w) > 0.5)
        {
            _386 = _381.u_inv_view[2].xyz;
        }
        else
        {
            _386 = fast::normalize(_381.u_camera_position.xyz - worldPos);
        }
        float3 view = _386;
        rim = _237.u_fx.z * powr(1.0 - fast::clamp(abs(dot(normal, view)), 0.0, 1.0), _237.u_shape.w);
    }
    float3 color = base.xyz;
    float alpha = base.w;
    if (_237.u_fx.x > 0.0)
    {
        float3 param_7 = p + float3(17.1000003814697265625, 8.3999996185302734375, 11.69999980926513671875);
        float2 field = float2(_noise, gsFxNoise(param_7)) - float2(0.5);
        float2 shift = ((field + (float3x3(_381.u_view[0].xyz, _381.u_view[1].xyz, _381.u_view[2].xyz) * normal).xy) * _237.u_fx.x) * float2(_237.u_target.z, 1.0);
        float2 margin = fast::min(screen, float2(1.0) - screen);
        shift *= smoothstep(0.0, _237.u_fx.x * 1.5, fast::min(margin.x, margin.y));
        float3 warped = u_background.sample(u_backgroundSmplr, fast::clamp(screen + shift, float2(0.0), float2(1.0)), level(0.0)).xyz;
        color = mix(warped, base.xyz, float3(base.w));
        alpha = 1.0;
    }
    return float4(color + (_237.u_edge.xyz * (edge + rim)), alpha * coverage);
}

fragment main0_out main0(main0_in in [[stage_in]], constant PerFrame& _381 [[buffer(0)]], constant SurfaceFx& _237 [[buffer(3)]], constant Material& _519 [[buffer(8)]], texture2d<float> u_background [[texture(4)]], texture2d<float> u_scene_depth [[texture(5)]], texture2d<float> u_base_color [[texture(9)]], texture2d<float> u_emissive [[texture(13)]], sampler u_backgroundSmplr [[sampler(4)]], sampler u_scene_depthSmplr [[sampler(5)]], sampler u_base_colorSmplr [[sampler(9)]], sampler u_emissiveSmplr [[sampler(13)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float4 base = _519.u_base_color_factor;
    if (_519.u_texture_mask.x > 0.5)
    {
        base *= u_base_color.sample(u_base_colorSmplr, in.v_uv);
    }
    float3 emission = _519.u_emissive_factor.xyz * _519.u_emissive_factor.w;
    if (_519.u_material_extra.x > 0.5)
    {
        emission *= u_emissive.sample(u_emissiveSmplr, in.v_uv).xyz;
    }
    float4 param = base;
    float3 param_1 = fast::normalize(in.v_normal);
    float3 param_2 = in.v_local;
    float3 param_3 = in.v_world;
    float4 _569 = gsSurfaceEffect(param, param_1, param_2, param_3, _237, gl_FragCoord, u_scene_depth, u_scene_depthSmplr, _381, u_background, u_backgroundSmplr);
    out.out_color = _569;
    float4 _571 = out.out_color;
    float3 _573 = _571.xyz + emission;
    out.out_color.x = _573.x;
    out.out_color.y = _573.y;
    out.out_color.z = _573.z;
    return out;
}
