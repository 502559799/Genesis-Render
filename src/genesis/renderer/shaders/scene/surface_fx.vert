#include "common/ubo_layout.h"

GS_IN(0, vec3, a_position);
GS_IN(1, vec3, a_normal);
GS_IN(3, vec2, a_uv0);
GS_OUT(0, vec3, v_world);
GS_OUT(1, vec3, v_normal);
GS_OUT(2, vec3, v_local);
GS_OUT(3, vec2, v_uv);

void main()
{
    vec4 world = u_model * vec4(a_position, 1.0);
    v_world = world.xyz;
    v_normal = mat3(u_normal_matrix) * a_normal;
    v_local = a_position;
    v_uv = a_uv0 * u_uv_transform.xy + u_uv_transform.zw;
    gl_Position = u_view_projection * world;
}
