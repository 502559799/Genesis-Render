/*
 * Genesis Render - 3D Gaussian Splatting analytical EWA fragment shader.
 *
 * Evaluates min(max_alpha, opacity * exp(-0.5 * r^2)) and outputs premultiplied
 * RGBA for exact back-to-front compositing matching gsplat.  Uses zero textures
 * and zero non-uniform derivatives for 4-backend (GL/VK/Metal/WebGPU) parity.
 */
#include "common/genesis_shader.h"

GS_IN(0, vec2, v_sigma_uv);
GS_IN(1, vec4, v_color);

GS_OUT(0, vec4, out_color);

GS_PUSH(PushConstants)
{
    vec4 u_gsplat_params; // x = max_r2, y = alpha_cutoff, z = max_alpha, w = premultiply
};

void main()
{
    float r2 = dot(v_sigma_uv, v_sigma_uv);
    if (r2 > u_gsplat_params.x)
        discard;
    float alpha = min(u_gsplat_params.z, v_color.a * exp(-0.5 * r2));
    if (alpha < u_gsplat_params.y)
        discard;
    vec3 rgb = (u_gsplat_params.w > 0.5) ? (v_color.rgb * alpha) : v_color.rgb;
    out_color = vec4(rgb, alpha);
}
