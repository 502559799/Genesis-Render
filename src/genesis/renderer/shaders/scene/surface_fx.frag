#include "common/ubo_layout.h"
#include "common/depth_fade.h"

GS_IN(0, vec3, v_world);
GS_IN(1, vec3, v_normal);
GS_IN(2, vec3, v_local);
GS_IN(3, vec2, v_uv);
GS_OUT(0, vec4, out_color);

GS_UBO(0, 3, SurfaceFx)
{
    vec4 u_fx;         // distortion, dissolve, fresnel strength, depth fade
    vec4 u_shape;      // noise scale, flow speed, edge width, fresnel exponent
    vec4 u_edge;       // HDR dissolve and rim tint
    vec4 u_depth_coeff;
    vec4 u_target;     // inverse width, inverse height, height / width, unused
};
GS_TEX2D(0, 4, u_background);
GS_TEX2D(0, 5, u_scene_depth);
GS_TEX2D(1, 1, u_base_color);
GS_TEX2D(1, 5, u_emissive);

// Integer hashing avoids sin-based noise diverging between shader compilers.
float cell(ivec3 p)
{
    uvec3 q = uvec3(p);
    uint h = q.x * 1597334677u ^ q.y * 3812015801u ^ q.z * 2798796415u;
    h = (h ^ (h >> 16u)) * 2246822519u;
    return float((h ^ (h >> 13u)) & 65535u) / 65535.0;
}

float valueNoise(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = mix(cell(i), cell(i + ivec3(1,0,0)), f.x);
    float b = mix(cell(i + ivec3(0,1,0)), cell(i + ivec3(1,1,0)), f.x);
    float c = mix(cell(i + ivec3(0,0,1)), cell(i + ivec3(1,0,1)), f.x);
    float d = mix(cell(i + ivec3(0,1,1)), cell(i + ivec3(1,1,1)), f.x);
    return mix(mix(a, b, f.y), mix(c, d, f.y), f.z);
}

void main()
{
    vec4 base = u_base_color_factor;
    if (u_texture_mask.x > 0.5) base *= texture(u_base_color, v_uv);
    vec3 emission = u_emissive_factor.rgb * u_emissive_factor.a;
    if (u_material_extra.x > 0.5) emission *= texture(u_emissive, v_uv).rgb;
    vec2 screen = gl_FragCoord.xy * u_target.xy;
    float coverage = 1.0;
    if (u_fx.w > 0.0)
    {
        float z = textureLod(u_scene_depth, screen, 0.0).r;
        coverage = gsDepthFade(z, gl_FragCoord.z, u_fx.w, u_depth_coeff);
    }
    if (coverage <= 0.0 || u_fx.y >= 1.0) discard;
    vec3 normal = normalize(v_normal);
    vec3 p = v_local * u_shape.x + vec3(0.37, -1.0, 0.29) * (u_frame_params.x * u_shape.y);
    float noise = 0.5;
    if (u_fx.x > 0.0 || u_fx.y > 0.0) noise = valueNoise(p);
    float edge = 0.0;
    if (u_fx.y > 0.0)
    {
        float delta = noise - u_fx.y;
        if (delta < 0.0) discard;
        if (u_shape.z > 0.0) edge = 1.0 - smoothstep(0.0, u_shape.z, delta);
    }
    float rim = 0.0;
    if (u_fx.z > 0.0)
    {
        vec3 view = abs(u_projection[3][3]) > 0.5 ? u_inv_view[2].xyz : normalize(u_camera_position.xyz - v_world);
        rim = u_fx.z * pow(1.0 - clamp(abs(dot(normal, view)), 0.0, 1.0), u_shape.w);
    }
    vec3 color = base.rgb;
    float alpha = base.a;
    if (u_fx.x > 0.0)
    {
        // Front faces bend the captured image. Noise supplies the turbulent
        // component on flat quads. Attenuate offsets near the screen border.
        vec2 field = vec2(noise, valueNoise(p + vec3(17.1, 8.4, 11.7))) - 0.5;
        vec2 shift = (field + (mat3(u_view) * normal).xy) * u_fx.x * vec2(u_target.z, 1.0);
        vec2 margin = min(screen, 1.0 - screen);
        shift *= smoothstep(0.0, u_fx.x * 1.5, min(margin.x, margin.y));
        vec3 warped = textureLod(u_background, clamp(screen + shift, 0.0, 1.0), 0.0).rgb;
        color = mix(warped, base.rgb, base.a);
        alpha = 1.0;
    }
    out_color = vec4(color + emission + u_edge.rgb * (edge + rim), alpha * coverage);
}
