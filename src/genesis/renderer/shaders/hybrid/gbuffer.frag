/* Genesis Render - hybrid GBuffer fragment stage */
#include "common/genesis_shader.h"

GS_IN(0, vec3, v_world_position);
GS_IN(1, vec3, v_world_normal);
GS_PUSH(PushConstants) { vec4 base_color; vec4 material; } push_constants;

layout(location = 0) out vec4 out_position;
layout(location = 1) out vec4 out_normal;
layout(location = 2) out vec4 out_albedo;
layout(location = 3) out vec4 out_material;

void main()
{
    vec3 albedo = push_constants.base_color.rgb;
    if (push_constants.material.z > 0.5)
    {
        float checker = mod(floor(v_world_position.x) + floor(v_world_position.z), 2.0);
        albedo = mix(albedo * 0.35, albedo, checker);
    }
    out_position = vec4(v_world_position, 1.0);
    out_normal = vec4(normalize(v_world_normal), 1.0);
    out_albedo = vec4(albedo, 1.0);
    out_material = vec4(push_constants.material.x, push_constants.material.y, 0.0, 1.0);
}
