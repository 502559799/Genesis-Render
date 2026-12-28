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
float3 gsFxPosition(thread const float3& localPos, constant SurfaceFx& _230)
{
    return (localPos * _230.u_shape.x) + (float3(0.37000000476837158203125, -1.0, 0.2899999916553497314453125) * (_230.u_target.w * _230.u_shape.y));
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
float gsFxEdge(thread const float& field, constant SurfaceFx& _230)
{
    float delta = field - _230.u_fx.y;
    bool _255 = delta < 0.0;
    bool _262;
    if (!_255)
    {
        _262 = _230.u_fx.y >= 1.0;
    }
    else
    {
        _262 = _255;
    }
    if (_262)
    {
        discard_fragment();
    }
    float _269;
    if (_230.u_shape.z > 0.0)
    {
        _269 = 1.0 - smoothstep(0.0, _230.u_shape.z, delta);
    }
    else
    {
        _269 = 0.0;
    }
    return _269;
}

fragment main0_out main0(main0_in in [[stage_in]], constant SurfaceFx& _230 [[buffer(3)]], constant Material& _284 [[buffer(8)]], texture2d<float> u_scene_depth [[texture(5)]], texture2d<float> u_base_color [[texture(9)]], sampler u_scene_depthSmplr [[sampler(5)]], sampler u_base_colorSmplr [[sampler(9)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float alpha = _284.u_base_color_factor.w;
    if (_284.u_texture_mask.x > 0.5)
    {
        alpha *= u_base_color.sample(u_base_colorSmplr, in.v_uv).w;
    }
    float cov = 1.0;
    if (_230.u_fx.w > 0.0)
    {
        float z = u_scene_depth.sample(u_scene_depthSmplr, (gl_FragCoord.xy * _230.u_target.xy), level(0.0)).x;
        float param = z;
        float param_1 = gl_FragCoord.z;
        float param_2 = _230.u_fx.w;
        float4 param_3 = _230.u_depth_coeff;
        cov = gsDepthFade(param, param_1, param_2, param_3);
    }
    bool _341 = cov <= 0.0;
    bool _348;
    if (!_341)
    {
        _348 = _230.u_fx.y >= 1.0;
    }
    else
    {
        _348 = _341;
    }
    if (_348)
    {
        discard_fragment();
    }
    if (_230.u_fx.y > 0.0)
    {
        float3 param_4 = in.v_local;
        float3 param_5 = gsFxPosition(param_4, _230);
        float param_6 = gsFxNoise(param_5);
        float _365 = gsFxEdge(param_6, _230);
    }
    out.out_color = float4(1.0, float((alpha * cov) <= 0.00999999977648258209228515625), 1.0, 1.0);
    return out;
}
