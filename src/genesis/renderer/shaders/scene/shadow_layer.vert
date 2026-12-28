#include "common/genesis_shader.h"

GS_IN(0, vec3, a_position);
GS_OUT(0, vec3, v_local);
GS_PUSH(PushConstants)
{
    mat4 u_shadow_vp;
    mat4 u_shadow_model;
};

void main()
{
    v_local = a_position;
    gl_Position = u_shadow_vp * u_shadow_model * vec4(a_position, 1.0);
}
