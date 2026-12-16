/*
 * Genesis Render - GPU Driven instanced PBR mesh pass (vertex)
 *
 * Pairs directly with `scene/pbr_mesh.frag` (full PBR, IBL, CSM shadows, Forward+).
 *   - Vulkan / Metal / WebGPU: reads compacted instance IDs from set 2 binding 2
 *     and full transforms from set 2 binding 1 (read-only storage buffers).
 *   - OpenGL 4.1 fallback: reads chunked visible instance transforms from a
 *     128-instance std140 UBO at set 2 binding 1 (16,384 bytes = GL 4.1 minimum).
 */
#include "common/genesis_shader.h"
#include "common/ubo_layout.h"

GS_IN(0, vec3, a_position);
GS_IN(1, vec3, a_normal);
GS_IN(2, vec4, a_tangent);
GS_IN(3, vec2, a_uv0);
GS_IN(4, vec2, a_uv1);
GS_IN(5, vec4, a_joints);
GS_IN(6, vec4, a_weights);

GS_OUT(0, vec3, v_world_position);
GS_OUT(1, vec3, v_normal);
GS_OUT(2, vec4, v_tangent);
GS_OUT(3, vec2, v_uv0);
GS_OUT(4, vec2, v_uv1);

#if defined(GENESIS_GLSL)
struct GpuInstancedChunkItem
{
    mat4 model;
    mat4 normal_matrix;
};

GS_UBO(2, 1, GpuInstancedChunk)
{
    GpuInstancedChunkItem u_chunk_instances[128];
};
#else
struct GpuInstance
{
    mat4 model;
    mat4 normal_matrix;
    vec4 bounds_sphere;
    uvec4 meta;
};

GS_SSBO_RO(2, 1, GpuInstances) { GpuInstance instances[]; } gpu_instances;
GS_SSBO_RO(2, 2, GpuVisibleIndices) { uint indices[]; } gpu_visible;

GS_PUSH(PushConstants)
{
    uvec4 u_batch_params; // x = vis_offset, y = wireframe, z = batch_id, w = reserved
};
#endif

void main()
{
#if defined(GENESIS_GLSL)
    uint local_id = GS_INSTANCE_ID;
    mat4 inst_model = u_chunk_instances[local_id].model;
    mat4 inst_normal = u_chunk_instances[local_id].normal_matrix;
#else
    uint inst_id = gpu_visible.indices[u_batch_params.x + GS_INSTANCE_ID];
    mat4 inst_model = gpu_instances.instances[inst_id].model;
    mat4 inst_normal = gpu_instances.instances[inst_id].normal_matrix;
#endif

    vec4 world_position = inst_model * vec4(a_position, 1.0);
    v_world_position = world_position.xyz;

    mat3 normal_matrix = mat3(inst_normal);
    v_normal = normalize(normal_matrix * a_normal);
    vec3 tangent = normalize(normal_matrix * a_tangent.xyz);
    tangent = normalize(tangent - v_normal * dot(v_normal, tangent));
    v_tangent = vec4(tangent, a_tangent.w);

    v_uv0 = a_uv0 * u_uv_transform.xy + u_uv_transform.zw;
    v_uv1 = a_uv1;

    gl_Position = u_view_projection * world_position;
}
