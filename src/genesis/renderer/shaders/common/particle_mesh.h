// Mesh particles share indexed scene geometry. Fit the longest local axis
// to the authored size, then spin about a tilted world-space axis.
GS_UBO(0, 0, BatchParams)
{
    mat4 u_batch_view_proj;
    vec4 u_batch_params; // local bounds centre and reciprocal longest extent
    vec4 u_batch_cutout;
    vec4 u_batch_extra;  // x = unused, y = alpha cutoff, z = overdraw weight, w = unused
};
GS_IN(0, vec3, a_position);
GS_IN(1, vec3, a_normal);
GS_IN(3, vec2, a_uv);
GS_OUT(0, vec2, v_uv);
GS_OUT(1, vec4, v_color);
GS_OUT(2, vec4, v_params);
GS_OUT(3, vec4, v_outline);

vec3 rotateParticle(vec3 v, vec3 axis, float c, float s)
{
    return c*v + s*cross(axis,v) + axis*dot(axis,v)*(1.0-c);
}

void meshVertex(vec4 position_size, vec4 color, float spin)
{
    vec3 axis = normalize(vec3(0.48,1.0,0.32));
    float c = cos(spin), s = sin(spin);
    vec3 local = (a_position - u_batch_params.xyz) * (u_batch_params.w * position_size.w);
    vec3 pos = position_size.xyz + rotateParticle(local, axis, c, s);
    vec3 normal = rotateParticle(a_normal, axis, c, s);
    // Cheap fixed key and fill for faceted debris, independent of scene lights.
    float light = 0.32 + 0.68 * max(0.0, dot(normal, normalize(vec3(-0.45,0.8,0.6))));
    v_color = vec4(color.rgb * light, color.a);
    v_uv = a_uv;
    v_params = vec4(0.0, 0.0, u_batch_extra.y, u_batch_extra.z);
    v_outline = vec4(0.0);
    gl_Position = u_batch_view_proj * vec4(pos, 1.0);
}
