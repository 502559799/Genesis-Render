#include "common/depth_fade.h"
#include "common/surface_noise.h"
#ifdef GS_SURFACE_LAYER
// The physical layout already declares u_background. Reuse slot 8, a
// buffer-only binding in set 1, for depth on 16-sampler Metal/GL devices.
#ifdef GENESIS_MSL
GS_TEX2D(1, 0, u_scene_depth);
#else
GS_TEX2D(2, 2, u_scene_depth);
#endif
#else
GS_TEX2D(0, 4, u_background);
GS_TEX2D(0, 5, u_scene_depth);
#endif

vec4 gsSurfaceEffect(vec4 base, vec3 normal, vec3 localPos, vec3 worldPos)
{
    vec2 screen = gl_FragCoord.xy * u_target.xy;
    float coverage = 1.0;
    if (u_fx.w > 0.0)
    {
        float z = textureLod(u_scene_depth, screen, 0.0).r;
        coverage = gsDepthFade(z, gl_FragCoord.z, u_fx.w, u_depth_coeff);
    }
    if (coverage <= 0.0 || u_fx.y >= 1.0) discard;
    vec3 p = gsFxPosition(localPos);
    float noise = 0.5;
    if (u_fx.x > 0.0 || u_fx.y > 0.0) noise = gsFxNoise(p);
    float edge = 0.0;
    if (u_fx.y > 0.0) edge = gsFxEdge(noise);
    float rim = 0.0;
    if (u_fx.z > 0.0)
    {
        vec3 view = abs(u_projection[3][3]) > 0.5 ? u_inv_view[2].xyz : normalize(u_camera_position.xyz - worldPos);
        rim = u_fx.z * pow(1.0 - clamp(abs(dot(normal, view)), 0.0, 1.0), u_shape.w);
    }
    vec3 color = base.rgb;
    float alpha = base.a;
    if (u_fx.x > 0.0)
    {
        // Front faces bend the captured image. Noise supplies the turbulent
        // component on flat quads. Attenuate offsets near the screen border.
        vec2 field = vec2(noise, gsFxNoise(p + vec3(17.1, 8.4, 11.7))) - 0.5;
        vec2 shift = (field + (mat3(u_view) * normal).xy) * u_fx.x * vec2(u_target.z, 1.0);
        vec2 margin = min(screen, 1.0 - screen);
        shift *= smoothstep(0.0, u_fx.x * 1.5, min(margin.x, margin.y));
        vec3 warped = textureLod(u_background, clamp(screen + shift, 0.0, 1.0), 0.0).rgb;
#ifdef GS_SURFACE_LAYER
        // Keep an opaque lit surface visible and ramp in refraction continuously.
        color = mix(base.rgb, warped, (1.0 - base.a) + base.a * min(0.75, u_fx.x * 16.0));
#else
        color = mix(warped, base.rgb, base.a);
#endif
        alpha = 1.0;
    }
    return vec4(color + u_edge.rgb * (edge + rim), alpha * coverage);
}
