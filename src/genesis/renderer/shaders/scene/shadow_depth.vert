/*
 * Genesis Render - directional shadow map depth-only vertex shader.
 *
 * The light-view-projection and the per-draw model matrix travel in the
 * 128 byte push-constant block (two mat4).  The matching fragment shader
 * writes window-space depth into the colour target's .r channel so the
 * result can be sampled as an ordinary colour texture on every backend
 * (no sampler2DShadow / depth-aspect view differences).
 */
#include "common/genesis_shader.h"

GS_IN(0, vec3, a_position);

GS_PUSH(PushConstants)
{
    mat4 u_shadow_vp;
    mat4 u_shadow_model;
};

void main()
{
    gl_Position = u_shadow_vp * u_shadow_model * vec4(a_position, 1.0);
}
