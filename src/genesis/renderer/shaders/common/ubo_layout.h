/*
 * Genesis Render - uniform block layouts shared by every shader stage.
 *
 * !!! These layouts are mirrored byte-for-byte in C++ !!!
 *     src/genesis/renderer/render_ubo.hpp
 * Any change here must be reflected there (and vice versa).
 *
 * std140 rules used: only mat4, vec4 and float arrays appear, so the C++ side
 * can use plain structs with alignas(16) and no padding surprises.
 */
#ifndef GENESIS_UBO_LAYOUT_H
#define GENESIS_UBO_LAYOUT_H

#include "common/genesis_shader.h"

//----------------------------------------------------------------------
// set 0 / binding 0 - per frame (scene) data
//----------------------------------------------------------------------
GS_UBO(0, 0, PerFrame)
{
    mat4 u_view;
    mat4 u_projection;
    mat4 u_view_projection;
    mat4 u_inv_view_projection;
    mat4 u_inv_view;
    vec4 u_camera_position;  // xyz = world space eye, w = vertical fov (radians)
    vec4 u_frame_params;     // x = time (s), y = delta time (s), z = frame index, w = exposure
    vec4 u_viewport_params;  // x = width, y = height, z = 1/width, w = 1/height
    vec4 u_backend_params;   // x = unused, y = depth [0,1] (1) or [-1,1] (0), zw = unused
};

//----------------------------------------------------------------------
// set 0 / binding 1 - light array
//----------------------------------------------------------------------
struct GpuLight
{
    vec4 position_range;   // xyz = world position, w = range (point/spot)
    vec4 direction_cone;   // xyz = world direction (normalised), w = unused
    vec4 color_intensity;  // rgb = linear colour, w = intensity
    vec4 type_params;      // x = type (0 dir, 1 point, 2 spot), y = cos(inner),
                           // z = cos(outer), w = enabled (0/1)
};

GS_UBO(0, 1, Lights)
{
    GpuLight u_lights[GS_MAX_LIGHTS];
    vec4 u_light_count_params;    // x = total active lights, y = directional light count,
                                  // z = forward+ enabled (0/1), w = forward+ heatmap debug (0/1)
    vec4 u_ambient_color;         // rgb = linear ambient, w = ambient intensity
    // Cascaded directional shadow maps (1..4 cascades packed into a 2x2 atlas).
    mat4 u_shadow_matrices[4];
    vec4 u_shadow_splits;         // view-space far split distances [c0, c1, c2, c3]
    vec4 u_shadow_cascade_scales; // per-cascade texel/radius scale relative to cascade 0
    vec4 u_shadow_params;         // x = enabled (0/1), y = 1/atlas_size,
                                  // z = depth bias, w = normal bias
    vec4 u_shadow_options;        // x = PCF radius (texels), y = strength,
                                  // z = cascade count (1..4), w = debug cascade tint (0/1)
    vec4 u_fp_grid_params;        // x = tile size (px), y = tiles_x, z = tiles_y,
                                  // w = max lights per tile
};

//----------------------------------------------------------------------
// set 0 / binding 2 - environment / IBL parameters
//----------------------------------------------------------------------
GS_UBO(0, 2, Environment)
{
    vec4 u_env_params;    // x = env intensity, y = cos(rotation), z = sin(rotation), w = show skybox
    vec4 u_ibl_params;    // x = use IBL (0/1), y = prefilter mip count, z = max lod, w = unused
    vec4 u_sky_tint;      // procedural fallback sky colour (top)
    vec4 u_ground_tint;   // procedural fallback ground colour (bottom)
};

//----------------------------------------------------------------------
// set 1 / binding 0 - material
//----------------------------------------------------------------------
GS_UBO(1, 0, Material)
{
    vec4 u_base_color_factor;   // rgba, linear (already converted on the CPU)
    vec4 u_emissive_factor;     // rgb linear, a = emissive strength
    vec4 u_material_params0;    // x = metallic, y = roughness, z = normal scale, w = occlusion strength
    vec4 u_material_params1;    // x = alpha cutoff, y = alpha mode, z = double sided,
                                // w = shading model (0 Cook-Torrance, 1 Blinn-Phong, 2 unlit)
    vec4 u_texture_mask;        // x = base colour, y = metallic-roughness, z = normal, w = occlusion (0/1)
    vec4 u_material_extra;      // x = emissive texture (0/1), y = subsurface strength,
                                // z = sheen/cloth strength, w = sheen roughness
    vec4 u_uv_transform;        // xy = uv scale, zw = uv offset
    vec4 u_material_color2;     // rgb = subsurface / sheen tint (linear), a = transmission/thickness
#ifdef GS_PHYSICAL_MAPS
    vec4 u_sheen;
    vec4 u_attenuation;
    vec4 u_map_params;
#ifdef GS_MATERIAL_GRAPH
#include "common/material_ops.h"
    vec4 u_graph_outputs;
    vec4 u_graph_code[GS_GRAPH_LIMIT];
#endif
#endif
};

//----------------------------------------------------------------------
// set 2 / binding 0 - per draw (dynamic offset)
//----------------------------------------------------------------------
#ifndef GS_CUSTOM_PER_DRAW_UBO
GS_UBO(2, 0, PerDraw)
{
    mat4 u_model;
    mat4 u_normal_matrix;   // transpose(inverse(model)) upper 3x3
    vec4 u_object_params;   // x = pick id, y = wireframe (0/1), zw = unused
};
#endif

#endif // GENESIS_UBO_LAYOUT_H
