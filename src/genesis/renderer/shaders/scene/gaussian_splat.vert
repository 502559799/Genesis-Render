/*
 * Genesis Render - 3D Gaussian Splatting oriented EWA quad vertex shader.
 *
 * Each splat is expanded into a tight oriented bounding quad along the 2D
 * covariance principal axes (eigenvectors of Sigma_2D).  Because the quad axes
 * are orthogonal eigenvectors scaled by k*sqrt(lambda_i), the quadratic form
 * d^T Sigma_2D^{-1} d reduces identically to dot(v_sigma_uv, v_sigma_uv).
 */
#include "common/genesis_shader.h"

GS_IN(0, vec3, a_pos_ndc);
GS_IN(1, vec2, a_sigma_uv);
GS_IN(2, vec4, a_color);

GS_OUT(0, vec2, v_sigma_uv);
GS_OUT(1, vec4, v_color);

GS_PUSH(PushConstants)
{
    vec4 u_gsplat_params; // x = max_r2, y = alpha_cutoff, z = max_alpha, w = premultiply
};

void main()
{
    v_sigma_uv = a_sigma_uv;
    v_color = a_color;
    gl_Position = vec4(a_pos_ndc, 1.0);
}
