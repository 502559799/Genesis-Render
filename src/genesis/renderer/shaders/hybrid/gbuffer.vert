/* Genesis Render - hybrid GBuffer vertex stage */
#include "common/genesis_shader.h"

#include "instances.glsl"

GS_IN(0, vec3, a_position);
GS_IN(1, vec3, a_normal);
GS_IN(2, vec4, a_tangent);
GS_IN(3, vec2, a_uv0);
GS_IN(4, vec2, a_uv1);
GS_IN(5, vec4, a_joints);
GS_IN(6, vec4, a_weights);

GS_UBO(0, 0, HybridFrame) { mat4 view_projection; } frame;
GS_OUT(0, vec3, v_world_position);
GS_OUT(1, vec3, v_world_normal);

GS_OUT(2, vec4, v_instance_tint);
GS_OUT(3, vec3, v_instance_material);
void main()
{
#ifdef GENESIS_GLSL
    int index = gl_InstanceID;
#else
    int index = gl_InstanceIndex;
#endif
    HybridInstanceData instance = scene_instances.entries[index];
    v_world_position = (instance.world * vec4(a_position, 1.0)).xyz;
    v_instance_tint = instance.tint;
    v_instance_material = instance.material.xyz;
    v_world_normal = transpose(mat3(instance.inverse_world)) * a_normal;
    gl_Position = frame.view_projection * vec4(v_world_position, 1.0);
}
