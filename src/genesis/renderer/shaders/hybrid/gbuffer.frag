/* Genesis Render - hybrid GBuffer fragment stage */
#include "common/genesis_shader.h"
#include "checker.glsl"

GS_IN(0, vec3, v_world_position);
GS_IN(1, vec3, v_world_normal);
GS_IN(2, vec4, v_instance_tint);
GS_IN(3, vec3, v_instance_material);
GS_PUSH(PushConstants) { vec4 base_color; vec4 material; } push_constants;

layout(location = 0) out vec4 out_position;
layout(location = 1) out vec4 out_normal;
layout(location = 2) out vec4 out_albedo;
layout(location = 3) out vec4 out_material;

void main()
{
    vec3 albedo = push_constants.base_color.rgb * v_instance_tint.rgb;
    vec3 surface = mix(push_constants.material.xyz, v_instance_material, greaterThanEqual(v_instance_material, vec3(0)));
    // Screen-space derivatives must execute in uniform control flow on WebGPU.
    float checker = checkerFactor(v_world_position.xz, fwidth(v_world_position.xz));
    albedo *= mix(1.0, checker, step(0.5, surface.z));
    out_position = vec4(v_world_position, 1.0);
    out_normal = vec4(normalize(v_world_normal), 1.0);
    out_albedo = vec4(albedo, 1.0);
    out_material = vec4(surface.xy, 0.0, 1.0);
}
