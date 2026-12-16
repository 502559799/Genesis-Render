/*
 * Genesis Render - GPU Driven instanced directional shadow depth pass (vertex)
 *
 * Pairs directly with `scene/shadow_depth.frag`.
 */
#include "common/genesis_shader.h"

GS_IN(0, vec3, a_position);

GS_PUSH(PushConstants)
{
    mat4 u_shadow_vp;
    uvec4 u_batch_params; // x = vis_offset, yzw = reserved
};

#if defined(GENESIS_GLSL)
struct GpuInstancedChunkItem
{
    mat4 model;
    mat4 normal_matrix;
};

GS_UBO(0, 0, GpuInstancedChunk)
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

GS_SSBO_RO(0, 0, GpuInstances) { GpuInstance instances[]; } gpu_instances;
GS_SSBO_RO(0, 1, GpuVisibleIndices) { uint indices[]; } gpu_visible;
#endif

void main()
{
#if defined(GENESIS_GLSL)
    mat4 inst_model = u_chunk_instances[GS_INSTANCE_ID].model;
#else
    uint inst_id = gpu_visible.indices[u_batch_params.x + GS_INSTANCE_ID];
    mat4 inst_model = gpu_instances.instances[inst_id].model;
#endif
    gl_Position = u_shadow_vp * inst_model * vec4(a_position, 1.0);
}
