/*
 * Genesis Render - P1-6 Meshlet PBR pass (emulation vertex stage)
 *
 * Reads explicit per-meshlet cluster attributes (MeshletEmuVertex) and the
 * unified GpuMeshletDrawUBO (set 2, binding 0) so the emulation path evaluates
 * the exact same per-meshlet cone ratio against u_cull_camera as native Metal 3
 * and Vulkan VK_EXT_mesh_shader pipelines.
 */
#define GS_CUSTOM_PER_DRAW_UBO
#include "common/genesis_shader.h"
#include "common/ubo_layout.h"

GS_UBO(2, 0, GpuMeshletDrawUBO)
{
    mat4 u_model;
    mat4 u_normal_matrix;
    vec4 u_cull_planes[6];
    vec4 u_cull_camera; // xyz = cull camera world pos, w = max abs scale
    uvec4 u_counts;     // x = meshlet_count, y = flags, z = debug_mode, w = reserved
};

GS_IN(0, vec3, a_position);
GS_IN(1, vec3, a_normal);
GS_IN(2, vec4, a_tangent);
GS_IN(3, vec2, a_uv0);
GS_IN(4, vec2, a_uv1);
GS_IN(5, vec4, a_meshlet_bounds); // xyz = local bounds center, w = local radius
GS_IN(6, vec4, a_meshlet_cone);   // xyz = local cone axis, w = cone_cutoff
GS_IN(7, vec4, a_meshlet_meta);   // x = meshlet_id, yzw = reserved

GS_OUT(0, vec3, v_world_position);
GS_OUT(1, vec3, v_normal);
GS_OUT(2, vec4, v_tangent);
GS_OUT(3, vec2, v_uv0);
GS_OUT(4, vec2, v_uv1);
GS_OUT(5, vec4, v_meshlet_info); // x = meshlet_id, y = cone_valid (0/1), z = debug_mode, w = cone_ratio

void main()
{
    vec4 world_position = u_model * vec4(a_position, 1.0);
    v_world_position = world_position.xyz;

    mat3 normal_matrix = mat3(u_normal_matrix);
    v_normal = normalize(normal_matrix * a_normal);
    vec3 tangent = normalize(normal_matrix * a_tangent.xyz);
    tangent = normalize(tangent - v_normal * dot(v_normal, tangent));
    v_tangent = vec4(tangent, a_tangent.w);

    v_uv0 = a_uv0 * u_uv_transform.xy + u_uv_transform.zw;
    v_uv1 = a_uv1;

    // Evaluate exact per-meshlet normal-cone culling ratio against the active (or frozen) culling camera.
    vec3 world_center = (u_model * vec4(a_meshlet_bounds.xyz, 1.0)).xyz;
    float world_radius = a_meshlet_bounds.w * max(u_cull_camera.w, 1e-4);
    vec3 raw_axis = normal_matrix * a_meshlet_cone.xyz;
    float axis_len2 = dot(raw_axis, raw_axis);
    float cone_cutoff = a_meshlet_cone.w;
    bool cone_valid = ((u_counts.y & 8u) != 0u) && (cone_cutoff < 0.999) && (axis_len2 > 1e-8);
    float cone_ratio = 0.0;
    if (cone_valid)
    {
        vec3 world_axis = raw_axis * inversesqrt(axis_len2);
        vec3 v = world_center - u_cull_camera.xyz;
        float dist = length(v);
        cone_ratio = (dot(v, world_axis) + dist) / max(cone_cutoff * dist + world_radius + dist, 1e-4);
    }
    v_meshlet_info = vec4(a_meshlet_meta.x, cone_valid ? 1.0 : 0.0, float(u_counts.z), cone_ratio);

    gl_Position = u_view_projection * world_position;
}
