#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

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
    float2 v_uv0 [[user(locn3)]];
};

fragment main0_out main0(main0_in in [[stage_in]], constant Material& _15 [[buffer(8)]], texture2d<float> u_base_color [[texture(9)]], sampler u_base_colorSmplr [[sampler(9)]])
{
    main0_out out = {};
    float alpha = _15.u_base_color_factor.w;
    bool _28 = _15.u_texture_mask.x > 0.5;
    bool _35;
    if (_28)
    {
        _35 = _15.u_texture_mask.x < 1.5;
    }
    else
    {
        _35 = _28;
    }
    if (_35)
    {
        alpha *= u_base_color.sample(u_base_colorSmplr, in.v_uv0).w;
    }
    int alpha_mode = int(_15.u_material_params1.y + 0.5);
    bool _61 = alpha_mode == 1;
    bool _68;
    if (_61)
    {
        _68 = alpha < _15.u_material_params1.x;
    }
    else
    {
        _68 = _61;
    }
    if (_68)
    {
        discard_fragment();
    }
    out.out_color = float4(1.0, float(alpha <= 0.00999999977648258209228515625), 1.0, 1.0);
    return out;
}
