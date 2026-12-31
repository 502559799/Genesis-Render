// A single instance describes the screen-space covariance ellipse.
#include "common/genesis_shader.h"
GS_IN(0, vec4, a_center_k);
GS_IN(1, vec4, a_axes);
GS_IN(2, vec4, a_color);
GS_IN(3, vec2, a_alpha_limits);
GS_OUT(0, vec2, v_sigma_uv);
GS_OUT(1, vec4, v_color);
GS_OUT(2, vec2, v_alpha_limits);

void main()
{
#if defined(GENESIS_GLSL)
    int i = gl_VertexID;
#else
    int i = gl_VertexIndex;
#endif
    // Four vertices in triangle strip order, one strip per splat.
    vec2 corner = vec2((i & 1) != 0 ? 1.0 : -1.0, (i & 2) != 0 ? 1.0 : -1.0);
    vec2 offset = a_axes.xy * corner.x + a_axes.zw * corner.y;
    gl_Position = vec4(a_center_k.xy + offset, a_center_k.z, 1.0);
    v_sigma_uv = corner * a_center_k.w;
    v_color = a_color;
    v_alpha_limits = a_alpha_limits;
}
